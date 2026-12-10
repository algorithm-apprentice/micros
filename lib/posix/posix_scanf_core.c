#include "lib/posix/posix_scanf_core.h"

#include "lib/posix/posix_fpfmt_core.h"
#include "lib/posix/posix_wchar_core.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(wchar_t) == sizeof(int32_t), "wchar_t must be 32-bit");

enum {
    SC_EOF = -1,
    SC_MAX_POS = 32,
};

enum sc_len_mod {
    SC_LEN_NONE = 0,
    SC_LEN_HH,
    SC_LEN_H,
    SC_LEN_L,
    SC_LEN_LL,
    SC_LEN_J,
    SC_LEN_Z,
    SC_LEN_T,
    SC_LEN_CAP_L,
};

enum sc_arg_kind {
    SC_ARG_NONE = 0,
    SC_ARG_SCHAR,
    SC_ARG_SHORT,
    SC_ARG_INT,
    SC_ARG_LONG,
    SC_ARG_LLONG,
    SC_ARG_INTMAX,
    SC_ARG_SSIZE,
    SC_ARG_PTRDIFF,
    SC_ARG_UCHAR,
    SC_ARG_USHORT,
    SC_ARG_UINT,
    SC_ARG_ULONG,
    SC_ARG_ULLONG,
    SC_ARG_UINTMAX,
    SC_ARG_SIZE,
    SC_ARG_FLOAT,
    SC_ARG_DOUBLE,
    SC_ARG_LDOUBLE,
    SC_ARG_CHARP,
    SC_ARG_CHARPP,
    SC_ARG_WCHARP,
    SC_ARG_WCHARPP,
    SC_ARG_VOIDPP,
};

union sc_arg {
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

struct sc_in {
    const struct micros_scanf_ops *ops;
    size_t consumed;
};

struct sc_spec {
    size_t pos_index; /* 1-based when positional, 0 otherwise */
    bool suppress;
    bool alloc_m;
    bool has_width;
    size_t width;
    enum sc_len_mod len_mod;
    char conv;
    const char *scanset_start; /* points right after '[' for conv == '[' */
    const char *next_fmt;      /* points right after the conversion specifier */
};

static int sc_getc(struct sc_in *in)
{
    int ch = in->ops->getc_fn(in->ops->ctx);

    if (ch != SC_EOF) {
        ++in->consumed;
    }
    return ch;
}

static void sc_ungetc(struct sc_in *in, int ch)
{
    if (ch != SC_EOF) {
        (void)in->ops->ungetc_fn(in->ops->ctx, ch);
        if (in->consumed > 0) {
            --in->consumed;
        }
    }
}

static void sc_skip_ws(struct sc_in *in)
{
    for (;;) {
        int ch = sc_getc(in);

        if (ch == SC_EOF) {
            return;
        }
        if (!isspace((unsigned char)ch)) {
            sc_ungetc(in, ch);
            return;
        }
    }
}

static int sc_digit_val(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'z') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'Z') return 10 + (ch - 'A');
    return -1;
}

static bool sc_parse_spec(const char *p, struct sc_spec *out)
{
    *out = (struct sc_spec){0};

    /* Optional positional index n$ */
    if (*p >= '1' && *p <= '9') {
        const char *q = p;
        size_t val = 0;
        bool overflow = false;

        while (*q >= '0' && *q <= '9') {
            unsigned int d = (unsigned int)(*q - '0');

            if (val > (SIZE_MAX - d) / 10U) {
                overflow = true;
            } else {
                val = val * 10U + d;
            }
            ++q;
        }
        if (*q == '$') {
            if (overflow || val == 0 || val > SC_MAX_POS) {
                return false;
            }
            out->pos_index = val;
            p = q + 1;
        }
    }
    if (*p == '*') {
        if (out->pos_index != 0) {
            return false;
        }
        out->suppress = true;
        ++p;
    }
    if (*p >= '0' && *p <= '9') {
        size_t w = 0;

        while (*p >= '0' && *p <= '9') {
            unsigned int d = (unsigned int)(*p - '0');

            if (w > (SIZE_MAX - d) / 10U) {
                w = SIZE_MAX;
            } else {
                w = w * 10U + d;
            }
            ++p;
        }
        if (w == 0) {
            return false;
        }
        out->has_width = true;
        out->width = w;
    }
    if (*p == 'm') {
        out->alloc_m = true;
        ++p;
    }
    if (*p == 'h') {
        ++p;
        if (*p == 'h') {
            out->len_mod = SC_LEN_HH;
            ++p;
        } else {
            out->len_mod = SC_LEN_H;
        }
    } else if (*p == 'l') {
        ++p;
        if (*p == 'l') {
            out->len_mod = SC_LEN_LL;
            ++p;
        } else {
            out->len_mod = SC_LEN_L;
        }
    } else if (*p == 'j') {
        out->len_mod = SC_LEN_J;
        ++p;
    } else if (*p == 'z') {
        out->len_mod = SC_LEN_Z;
        ++p;
    } else if (*p == 't') {
        out->len_mod = SC_LEN_T;
        ++p;
    } else if (*p == 'L') {
        out->len_mod = SC_LEN_CAP_L;
        ++p;
    }

    if (*p == '\0') {
        return false;
    }
    out->conv = *p++;

    if (out->conv == 'C') {
        if (out->len_mod != SC_LEN_NONE) {
            return false;
        }
        out->conv = 'c';
        out->len_mod = SC_LEN_L;
    } else if (out->conv == 'S') {
        if (out->len_mod != SC_LEN_NONE) {
            return false;
        }
        out->conv = 's';
        out->len_mod = SC_LEN_L;
    }

    if (out->conv == '[') {
        const char *q = p;

        out->scanset_start = p;
        if (*q == '^') {
            ++q;
        }
        if (*q == ']') {
            ++q;
        }
        while (*q != '\0' && *q != ']') {
            ++q;
        }
        if (*q != ']') {
            return false;
        }
        p = q + 1;
    }
    if (out->alloc_m && out->conv != 'c' && out->conv != 's' && out->conv != '[') {
        return false;
    }
    if (out->conv == '%' && (out->pos_index != 0 || out->suppress || out->has_width
                             || out->alloc_m || out->len_mod != SC_LEN_NONE)) {
        return false;
    }
    out->next_fmt = p;
    return true;
}

static enum sc_arg_kind sc_spec_arg_kind(const struct sc_spec *sp)
{
    if (sp->suppress || sp->conv == '%') {
        return SC_ARG_NONE;
    }
    switch (sp->conv) {
    case 'd':
    case 'i':
    case 'n':
        switch (sp->len_mod) {
        case SC_LEN_HH: return SC_ARG_SCHAR;
        case SC_LEN_H: return SC_ARG_SHORT;
        case SC_LEN_L: return SC_ARG_LONG;
        case SC_LEN_LL: return SC_ARG_LLONG;
        case SC_LEN_J: return SC_ARG_INTMAX;
        case SC_LEN_Z: return SC_ARG_SSIZE;
        case SC_LEN_T: return SC_ARG_PTRDIFF;
        default: return SC_ARG_INT;
        }
    case 'o':
    case 'u':
    case 'x':
    case 'X':
        switch (sp->len_mod) {
        case SC_LEN_HH: return SC_ARG_UCHAR;
        case SC_LEN_H: return SC_ARG_USHORT;
        case SC_LEN_L: return SC_ARG_ULONG;
        case SC_LEN_LL: return SC_ARG_ULLONG;
        case SC_LEN_J: return SC_ARG_UINTMAX;
        case SC_LEN_Z: return SC_ARG_SIZE;
        case SC_LEN_T: return SC_ARG_SIZE;
        default: return SC_ARG_UINT;
        }
    case 'a':
    case 'A':
    case 'e':
    case 'E':
    case 'f':
    case 'F':
    case 'g':
    case 'G':
        if (sp->len_mod == SC_LEN_CAP_L) return SC_ARG_LDOUBLE;
        if (sp->len_mod == SC_LEN_L) return SC_ARG_DOUBLE;
        return SC_ARG_FLOAT;
    case 'c':
    case 's':
    case '[':
        if (sp->len_mod == SC_LEN_L) {
            return sp->alloc_m ? SC_ARG_WCHARPP : SC_ARG_WCHARP;
        }
        return sp->alloc_m ? SC_ARG_CHARPP : SC_ARG_CHARP;
    case 'p':
        return SC_ARG_VOIDPP;
    default:
        return SC_ARG_NONE;
    }
}

static union sc_arg sc_va_read_arg(va_list *ap, enum sc_arg_kind kind)
{
    union sc_arg a;

    memset(&a, 0, sizeof(a));
    switch (kind) {
    case SC_ARG_SCHAR: a.p_schar = va_arg(*ap, signed char *); break;
    case SC_ARG_SHORT: a.p_short = va_arg(*ap, short *); break;
    case SC_ARG_INT: a.p_int = va_arg(*ap, int *); break;
    case SC_ARG_LONG: a.p_long = va_arg(*ap, long *); break;
    case SC_ARG_LLONG: a.p_llong = va_arg(*ap, long long *); break;
    case SC_ARG_INTMAX: a.p_intmax = va_arg(*ap, intmax_t *); break;
    case SC_ARG_SSIZE: a.p_ptrdiff = va_arg(*ap, ptrdiff_t *); break;
    case SC_ARG_PTRDIFF: a.p_ptrdiff = va_arg(*ap, ptrdiff_t *); break;
    case SC_ARG_UCHAR: a.p_uchar = va_arg(*ap, unsigned char *); break;
    case SC_ARG_USHORT: a.p_ushort = va_arg(*ap, unsigned short *); break;
    case SC_ARG_UINT: a.p_uint = va_arg(*ap, unsigned int *); break;
    case SC_ARG_ULONG: a.p_ulong = va_arg(*ap, unsigned long *); break;
    case SC_ARG_ULLONG: a.p_ullong = va_arg(*ap, unsigned long long *); break;
    case SC_ARG_UINTMAX: a.p_uintmax = va_arg(*ap, uintmax_t *); break;
    case SC_ARG_SIZE: a.p_size = va_arg(*ap, size_t *); break;
    case SC_ARG_FLOAT: a.p_float = va_arg(*ap, float *); break;
    case SC_ARG_DOUBLE: a.p_double = va_arg(*ap, double *); break;
    case SC_ARG_LDOUBLE: a.p_ldouble = va_arg(*ap, long double *); break;
    case SC_ARG_CHARP: a.p_charp = va_arg(*ap, char *); break;
    case SC_ARG_CHARPP: a.p_charpp = va_arg(*ap, char **); break;
    case SC_ARG_WCHARP: a.p_wcharp = va_arg(*ap, wchar_t *); break;
    case SC_ARG_WCHARPP: a.p_wcharpp = va_arg(*ap, wchar_t **); break;
    case SC_ARG_VOIDPP: a.p_voidpp = va_arg(*ap, void **); break;
    case SC_ARG_NONE: break;
    }
    return a;
}

static bool sc_prepare_positional(
    const char *fmt,
    va_list *ap,
    bool *uses_pos_out,
    union sc_arg **args_out,
    size_t *max_pos_out,
    int *err_out
)
{
    uint8_t kinds[SC_MAX_POS];
    bool saw_pos = false;
    bool saw_seq = false;
    size_t max_pos = 0;
    const char *p = fmt;

    *uses_pos_out = false;
    *args_out = NULL;
    *max_pos_out = 0;
    memset(kinds, 0, sizeof(kinds));

    while (*p != '\0') {
        struct sc_spec sp;
        enum sc_arg_kind k;

        if (*p != '%') {
            ++p;
            continue;
        }
        ++p;
        if (!sc_parse_spec(p, &sp)) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return false;
        }
        p = sp.next_fmt;
        k = sc_spec_arg_kind(&sp);
        if (sp.conv != '%' && !sp.suppress) {
            if (k == SC_ARG_NONE) {
                if (err_out != NULL) {
                    *err_out = EINVAL;
                }
                return false;
            }
            if (sp.pos_index != 0) {
                saw_pos = true;
                if (kinds[sp.pos_index - 1U] != SC_ARG_NONE
                    && kinds[sp.pos_index - 1U] != (uint8_t)k) {
                    if (err_out != NULL) {
                        *err_out = EINVAL;
                    }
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
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return false;
    }
    for (size_t i = 0; i < max_pos; ++i) {
        if (kinds[i] == SC_ARG_NONE) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return false;
        }
    }
    {
        union sc_arg *table = (union sc_arg *)calloc(max_pos, sizeof(*table));

        if (table == NULL) {
            if (err_out != NULL) {
                *err_out = ENOMEM;
            }
            return false;
        }
        for (size_t i = 0; i < max_pos; ++i) {
            table[i] = sc_va_read_arg(ap, (enum sc_arg_kind)kinds[i]);
        }
        *uses_pos_out = true;
        *args_out = table;
        *max_pos_out = max_pos;
    }
    return true;
}

static void sc_store_signed(enum sc_arg_kind kind, union sc_arg arg, int64_t val)
{
    switch (kind) {
    case SC_ARG_SCHAR: *arg.p_schar = (signed char)val; break;
    case SC_ARG_SHORT: *arg.p_short = (short)val; break;
    case SC_ARG_INT: *arg.p_int = (int)val; break;
    case SC_ARG_LONG: *arg.p_long = (long)val; break;
    case SC_ARG_LLONG: *arg.p_llong = (long long)val; break;
    case SC_ARG_INTMAX: *arg.p_intmax = (intmax_t)val; break;
    case SC_ARG_SSIZE:
    case SC_ARG_PTRDIFF: *arg.p_ptrdiff = (ptrdiff_t)val; break;
    default: break;
    }
}

static void sc_store_unsigned(enum sc_arg_kind kind, union sc_arg arg, uint64_t val)
{
    switch (kind) {
    case SC_ARG_UCHAR: *arg.p_uchar = (unsigned char)val; break;
    case SC_ARG_USHORT: *arg.p_ushort = (unsigned short)val; break;
    case SC_ARG_UINT: *arg.p_uint = (unsigned int)val; break;
    case SC_ARG_ULONG: *arg.p_ulong = (unsigned long)val; break;
    case SC_ARG_ULLONG: *arg.p_ullong = (unsigned long long)val; break;
    case SC_ARG_UINTMAX: *arg.p_uintmax = (uintmax_t)val; break;
    case SC_ARG_SIZE: *arg.p_size = (size_t)val; break;
    default: break;
    }
}

static void sc_signed_bounds(enum sc_arg_kind kind, int64_t *min_out, int64_t *max_out)
{
    switch (kind) {
    case SC_ARG_SCHAR: *min_out = SCHAR_MIN; *max_out = SCHAR_MAX; return;
    case SC_ARG_SHORT: *min_out = SHRT_MIN; *max_out = SHRT_MAX; return;
    case SC_ARG_INT: *min_out = INT_MIN; *max_out = INT_MAX; return;
    case SC_ARG_LONG: *min_out = LONG_MIN; *max_out = LONG_MAX; return;
    case SC_ARG_LLONG: *min_out = LLONG_MIN; *max_out = LLONG_MAX; return;
    case SC_ARG_INTMAX: *min_out = INTMAX_MIN; *max_out = INTMAX_MAX; return;
    case SC_ARG_SSIZE:
    case SC_ARG_PTRDIFF: *min_out = PTRDIFF_MIN; *max_out = PTRDIFF_MAX; return;
    default: *min_out = INT64_MIN; *max_out = INT64_MAX; return;
    }
}

static uint64_t sc_unsigned_max(enum sc_arg_kind kind)
{
    switch (kind) {
    case SC_ARG_UCHAR: return (uint64_t)UCHAR_MAX;
    case SC_ARG_USHORT: return (uint64_t)USHRT_MAX;
    case SC_ARG_UINT: return (uint64_t)UINT_MAX;
    case SC_ARG_ULONG: return (uint64_t)ULONG_MAX;
    case SC_ARG_ULLONG: return (uint64_t)ULLONG_MAX;
    case SC_ARG_UINTMAX: return (uint64_t)UINTMAX_MAX;
    case SC_ARG_SIZE: return (uint64_t)SIZE_MAX;
    default: return UINT64_MAX;
    }
}

/* Result codes for per-conversion helpers. */
enum sc_status {
    SC_OK = 0,
    SC_MATCH_FAIL = 1,
    SC_INPUT_FAIL = 2,
    SC_MEM_FAIL = 3,
    SC_ILSEQ_FAIL = 4,
    SC_FMT_FAIL = 5,
};

/* Dynamic byte accumulator with small stack buffer for numeric tokens. */
struct sc_tok {
    char stack[64];
    char *data;
    size_t len;
    size_t cap;
};

static void sc_tok_init(struct sc_tok *t)
{
    t->data = t->stack;
    t->len = 0;
    t->cap = sizeof(t->stack);
    t->data[0] = '\0';
}

static void sc_tok_free(struct sc_tok *t)
{
    if (t->data != t->stack) {
        free(t->data);
    }
    t->data = t->stack;
    t->len = 0;
    t->cap = sizeof(t->stack);
}

static bool sc_tok_push(struct sc_tok *t, char ch)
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

static enum sc_status sc_scan_int(
    struct sc_in *in,
    const struct sc_spec *sp,
    enum sc_arg_kind kind,
    union sc_arg arg,
    int *err_out
)
{
    size_t rem = sp->has_width ? sp->width : SIZE_MAX;
    bool is_signed = (sp->conv == 'd' || sp->conv == 'i');
    unsigned int base = 10;
    bool neg = false;
    bool has_digit = false;
    bool overflow = false;
    uint64_t acc = 0;
    int ch;

    sc_skip_ws(in);
    ch = sc_getc(in);
    if (ch == SC_EOF) {
        return SC_INPUT_FAIL;
    }

    if (sp->conv == 'p' && ch == '(') {
        /* Match "(nil)" case-insensitively. */
        static const char nil_tail[] = "nil)";
        size_t idx = 0;

        --rem;
        while (idx < 4U && rem > 0) {
            int c2 = sc_getc(in);

            if (c2 == SC_EOF) {
                return SC_MATCH_FAIL;
            }
            if (tolower((unsigned char)c2) != (unsigned char)nil_tail[idx]) {
                sc_ungetc(in, c2);
                return SC_MATCH_FAIL;
            }
            ++idx;
            --rem;
        }
        if (idx != 4U) {
            return SC_MATCH_FAIL;
        }
        if (!sp->suppress) {
            *arg.p_voidpp = NULL;
        }
        return SC_OK;
    }

    if (sp->conv == 'o') base = 8;
    else if (sp->conv == 'x' || sp->conv == 'X' || sp->conv == 'p') base = 16;
    else if (sp->conv == 'i') base = 0;

    if (sp->conv != 'p' && (ch == '+' || ch == '-')) {
        neg = (ch == '-');
        --rem;
        if (rem == 0) {
            return SC_MATCH_FAIL;
        }
        ch = sc_getc(in);
        if (ch == SC_EOF) {
            return SC_MATCH_FAIL;
        }
    }

    if ((base == 0 || base == 16) && ch == '0') {
        has_digit = true;
        --rem;
        if (rem > 0) {
            int c2 = sc_getc(in);

            if (c2 == 'x' || c2 == 'X') {
                base = 16;
                has_digit = false;
                --rem;
            } else {
                sc_ungetc(in, c2);
                if (base == 0) {
                    base = 8;
                }
            }
        } else if (base == 0) {
            base = 8;
        }
    } else {
        if (base == 0) {
            base = 10;
        }
        sc_ungetc(in, ch);
    }

    {
        uint64_t ubase = (uint64_t)base;
        uint64_t lim_q = UINT64_MAX / ubase;
        uint64_t lim_r = UINT64_MAX % ubase;

        while (rem > 0) {
            int d;

            ch = sc_getc(in);
            if (ch == SC_EOF) {
                break;
            }
            d = sc_digit_val(ch);
            if (d < 0 || (unsigned int)d >= base) {
                sc_ungetc(in, ch);
                break;
            }
            has_digit = true;
            --rem;
            if (acc > lim_q || (acc == lim_q && (uint64_t)d > lim_r)) {
                overflow = true;
            } else {
                acc = acc * ubase + (uint64_t)d;
            }
        }
    }

    if (!has_digit) {
        return SC_MATCH_FAIL;
    }
    if (sp->suppress) {
        return SC_OK;
    }
    if (sp->conv == 'p') {
        *arg.p_voidpp = (void *)(uintptr_t)acc;
        return SC_OK;
    }
    if (is_signed) {
        int64_t min_s = INT64_MIN;
        int64_t max_s = INT64_MAX;
        int64_t sval;

        sc_signed_bounds(kind, &min_s, &max_s);
        if (neg) {
            uint64_t max_neg = (uint64_t)(-(min_s + 1)) + UINT64_C(1);

            if (overflow || acc > max_neg) {
                if (err_out != NULL) *err_out = ERANGE;
                sval = min_s;
            } else if (acc == max_neg) {
                sval = min_s;
            } else {
                sval = -(int64_t)acc;
            }
        } else {
            if (overflow || acc > (uint64_t)max_s) {
                if (err_out != NULL) *err_out = ERANGE;
                sval = max_s;
            } else {
                sval = (int64_t)acc;
            }
        }
        sc_store_signed(kind, arg, sval);
    } else {
        uint64_t max_u = sc_unsigned_max(kind);
        uint64_t uval;

        if (overflow || acc > max_u) {
            if (err_out != NULL) *err_out = ERANGE;
            uval = max_u;
        } else {
            uval = neg ? ((UINT64_C(0) - acc) & max_u) : acc;
        }
        sc_store_unsigned(kind, arg, uval);
    }
    return SC_OK;
}

static enum sc_status sc_scan_float(
    struct sc_in *in,
    const struct sc_spec *sp,
    enum sc_arg_kind kind,
    union sc_arg arg,
    int *err_out
)
{
    struct sc_tok tok;
    size_t rem = sp->has_width ? sp->width : SIZE_MAX;
    bool valid = false;
    int ch;

    sc_skip_ws(in);
    ch = sc_getc(in);
    if (ch == SC_EOF) {
        return SC_INPUT_FAIL;
    }
    sc_tok_init(&tok);

    if (ch == '+' || ch == '-') {
        if (!sc_tok_push(&tok, (char)ch)) {
            sc_tok_free(&tok);
            return SC_MEM_FAIL;
        }
        --rem;
        if (rem == 0) {
            sc_tok_free(&tok);
            return SC_MATCH_FAIL;
        }
        ch = sc_getc(in);
        if (ch == SC_EOF) {
            sc_tok_free(&tok);
            return SC_MATCH_FAIL;
        }
    }

    if (ch == 'i' || ch == 'I') {
        static const char inf_rest[] = "nf";
        static const char inity_rest[] = "inity";
        bool ok = sc_tok_push(&tok, (char)ch);

        --rem;
        for (size_t i = 0; ok && i < 2U; ++i) {
            if (rem == 0) {
                ok = false;
                break;
            }
            ch = sc_getc(in);
            if (ch == SC_EOF) {
                ok = false;
                break;
            }
            if (tolower((unsigned char)ch) != (unsigned char)inf_rest[i]) {
                sc_ungetc(in, ch);
                ok = false;
                break;
            }
            if (!sc_tok_push(&tok, (char)ch)) {
                sc_tok_free(&tok);
                return SC_MEM_FAIL;
            }
            --rem;
        }
        if (ok) {
            valid = true;
            if (rem > 0) {
                ch = sc_getc(in);
                if (ch == 'i' || ch == 'I') {
                    valid = false;
                    if (!sc_tok_push(&tok, (char)ch)) {
                        sc_tok_free(&tok);
                        return SC_MEM_FAIL;
                    }
                    --rem;
                    size_t i = 1U;
                    for (; i < 5U; ++i) {
                        if (rem == 0) {
                            break;
                        }
                        ch = sc_getc(in);
                        if (ch == SC_EOF) {
                            break;
                        }
                        if (tolower((unsigned char)ch) != (unsigned char)inity_rest[i]) {
                            sc_ungetc(in, ch);
                            break;
                        }
                        if (!sc_tok_push(&tok, (char)ch)) {
                            sc_tok_free(&tok);
                            return SC_MEM_FAIL;
                        }
                        --rem;
                    }
                    if (i == 5U) {
                        valid = true;
                    }
                } else {
                    sc_ungetc(in, ch);
                }
            }
        }
    } else if (ch == 'n' || ch == 'N') {
        static const char nan_rest[] = "an";
        bool ok = sc_tok_push(&tok, (char)ch);

        --rem;
        for (size_t i = 0; ok && i < 2U; ++i) {
            if (rem == 0) {
                ok = false;
                break;
            }
            ch = sc_getc(in);
            if (ch == SC_EOF) {
                ok = false;
                break;
            }
            if (tolower((unsigned char)ch) != (unsigned char)nan_rest[i]) {
                sc_ungetc(in, ch);
                ok = false;
                break;
            }
            if (!sc_tok_push(&tok, (char)ch)) {
                sc_tok_free(&tok);
                return SC_MEM_FAIL;
            }
            --rem;
        }
        if (ok) {
            valid = true;
            if (rem > 0) {
                ch = sc_getc(in);
                if (ch == '(') {
                    valid = false;
                    if (!sc_tok_push(&tok, (char)ch)) {
                        sc_tok_free(&tok);
                        return SC_MEM_FAIL;
                    }
                    --rem;
                    while (rem > 0) {
                        ch = sc_getc(in);
                        if (ch == SC_EOF) {
                            break;
                        }
                        if (ch == ')') {
                            if (!sc_tok_push(&tok, ')')) {
                                sc_tok_free(&tok);
                                return SC_MEM_FAIL;
                            }
                            --rem;
                            valid = true;
                            break;
                        }
                        if (!isalnum((unsigned char)ch) && ch != '_') {
                            sc_ungetc(in, ch);
                            break;
                        }
                        if (!sc_tok_push(&tok, (char)ch)) {
                            sc_tok_free(&tok);
                            return SC_MEM_FAIL;
                        }
                        --rem;
                    }
                } else {
                    sc_ungetc(in, ch);
                }
            }
        }
    } else {
        bool is_hex = false;
        bool has_digits = false;
        bool has_dot = false;

        if (ch == '0') {
            if (!sc_tok_push(&tok, '0')) {
                sc_tok_free(&tok);
                return SC_MEM_FAIL;
            }
            has_digits = true;
            --rem;
            if (rem > 0) {
                int c2 = sc_getc(in);

                if (c2 == 'x' || c2 == 'X') {
                    if (!sc_tok_push(&tok, (char)c2)) {
                        sc_tok_free(&tok);
                        return SC_MEM_FAIL;
                    }
                    is_hex = true;
                    has_digits = false;
                    --rem;
                } else {
                    sc_ungetc(in, c2);
                }
            }
        } else if (isdigit((unsigned char)ch) || ch == '.') {
            if (!sc_tok_push(&tok, (char)ch)) {
                sc_tok_free(&tok);
                return SC_MEM_FAIL;
            }
            if (ch == '.') {
                has_dot = true;
            } else {
                has_digits = true;
            }
            --rem;
        } else {
            sc_ungetc(in, ch);
            sc_tok_free(&tok);
            return SC_MATCH_FAIL;
        }

        while (rem > 0) {
            ch = sc_getc(in);
            if (ch == SC_EOF) {
                break;
            }
            if (is_hex ? isxdigit((unsigned char)ch) : isdigit((unsigned char)ch)) {
                if (!sc_tok_push(&tok, (char)ch)) {
                    sc_tok_free(&tok);
                    return SC_MEM_FAIL;
                }
                has_digits = true;
                --rem;
            } else if (ch == '.' && !has_dot) {
                if (!sc_tok_push(&tok, '.')) {
                    sc_tok_free(&tok);
                    return SC_MEM_FAIL;
                }
                has_dot = true;
                --rem;
            } else {
                sc_ungetc(in, ch);
                break;
            }
        }

        if (has_digits) {
            valid = true;
            if (rem > 0) {
                ch = sc_getc(in);
                if (is_hex ? (ch == 'p' || ch == 'P') : (ch == 'e' || ch == 'E')) {
                    bool exp_digits = false;

                    valid = false;
                    if (!sc_tok_push(&tok, (char)ch)) {
                        sc_tok_free(&tok);
                        return SC_MEM_FAIL;
                    }
                    --rem;
                    if (rem > 0) {
                        ch = sc_getc(in);
                        if (ch == '+' || ch == '-') {
                            if (!sc_tok_push(&tok, (char)ch)) {
                                sc_tok_free(&tok);
                                return SC_MEM_FAIL;
                            }
                            --rem;
                        } else {
                            sc_ungetc(in, ch);
                        }
                    }
                    while (rem > 0) {
                        ch = sc_getc(in);
                        if (ch == SC_EOF) {
                            break;
                        }
                        if (!isdigit((unsigned char)ch)) {
                            sc_ungetc(in, ch);
                            break;
                        }
                        if (!sc_tok_push(&tok, (char)ch)) {
                            sc_tok_free(&tok);
                            return SC_MEM_FAIL;
                        }
                        exp_digits = true;
                        --rem;
                    }
                    valid = exp_digits;
                } else {
                    sc_ungetc(in, ch);
                }
            }
        }
    }

    if (!valid) {
        sc_tok_free(&tok);
        return SC_MATCH_FAIL;
    }
    if (!sp->suppress) {
        const char *end = NULL;
        bool erange = false;

        if (kind == SC_ARG_FLOAT) {
            uint32_t bits = micros_fpfmt_strtof_bits(tok.data, &end, &erange, in->ops->fenv);
            float fval;

            memcpy(&fval, &bits, sizeof(fval));
            *arg.p_float = fval;
        } else {
            uint64_t bits = micros_fpfmt_strtod_bits(tok.data, &end, &erange, in->ops->fenv);

            if (kind == SC_ARG_LDOUBLE) {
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
    sc_tok_free(&tok);
    return SC_OK;
}

static void sc_build_scanset(const char *start, uint8_t bits[32])
{
    bool invert = false;
    const char *p = start;

    memset(bits, 0, 32U);
    if (*p == '^') {
        invert = true;
        ++p;
    }
    if (*p == ']') {
        unsigned int idx = (unsigned char)']';

        bits[idx >> 3] |= (uint8_t)(1U << (idx & 7U));
        ++p;
    }
    while (*p != '\0' && *p != ']') {
        if (p[1] == '-' && p[2] != '\0' && p[2] != ']') {
            unsigned int lo = (unsigned char)p[0];
            unsigned int hi = (unsigned char)p[2];

            if (lo <= hi) {
                for (unsigned int c = lo; c <= hi; ++c) {
                    bits[c >> 3] |= (uint8_t)(1U << (c & 7U));
                }
            } else {
                unsigned int dash = (unsigned char)'-';

                bits[lo >> 3] |= (uint8_t)(1U << (lo & 7U));
                bits[dash >> 3] |= (uint8_t)(1U << (dash & 7U));
                bits[hi >> 3] |= (uint8_t)(1U << (hi & 7U));
            }
            p += 3;
        } else {
            unsigned int c = (unsigned char)*p;

            bits[c >> 3] |= (uint8_t)(1U << (c & 7U));
            ++p;
        }
    }
    if (invert) {
        for (size_t i = 0; i < 32U; ++i) {
            bits[i] = (uint8_t)(~bits[i]);
        }
    }
}

static bool sc_scanset_has(const uint8_t bits[32], unsigned char c)
{
    return (bits[c >> 3] & (uint8_t)(1U << (c & 7U))) != 0;
}

static enum sc_status sc_scan_bytes_str(
    struct sc_in *in,
    const struct sc_spec *sp,
    union sc_arg arg
)
{
    uint8_t set[32];
    bool is_c = (sp->conv == 'c');
    bool is_set = (sp->conv == '[');
    size_t max_bytes = is_c ? (sp->has_width ? sp->width : 1U)
                            : (sp->has_width ? sp->width : SIZE_MAX);
    bool do_alloc = sp->alloc_m && !sp->suppress;
    char *dst = (!sp->suppress && !do_alloc) ? arg.p_charp : NULL;
    char *heap = NULL;
    size_t cap = 0;
    size_t len = 0;
    bool hit_eof = false;

    if (is_set) {
        sc_build_scanset(sp->scanset_start, set);
    }
    if (sp->conv == 's') {
        sc_skip_ws(in);
    }
    if (do_alloc) {
        size_t init_cap = (is_c && max_bytes < 64U) ? max_bytes : 32U;

        if (init_cap == 0) {
            init_cap = 1U;
        }
        heap = (char *)malloc(init_cap);
        if (heap == NULL) {
            return SC_MEM_FAIL;
        }
        cap = init_cap;
    }

    while (len < max_bytes) {
        int ch = sc_getc(in);

        if (ch == SC_EOF) {
            hit_eof = true;
            if (is_c) {
                free(heap);
                return SC_INPUT_FAIL;
            }
            break;
        }
        if (sp->conv == 's' && isspace((unsigned char)ch)) {
            sc_ungetc(in, ch);
            break;
        }
        if (is_set && !sc_scanset_has(set, (unsigned char)ch)) {
            sc_ungetc(in, ch);
            break;
        }
        if (do_alloc) {
            size_t need = is_c ? (len + 1U) : (len + 2U);

            if (need > cap) {
                size_t ncap = cap;
                char *grown;

                while (ncap < need) {
                    if (ncap > SIZE_MAX / 2U) {
                        ncap = need;
                        break;
                    }
                    ncap *= 2U;
                }
                grown = (char *)realloc(heap, ncap);
                if (grown == NULL) {
                    free(heap);
                    return SC_MEM_FAIL;
                }
                heap = grown;
                cap = ncap;
            }
            heap[len++] = (char)ch;
        } else if (dst != NULL) {
            dst[len++] = (char)ch;
        } else {
            ++len;
        }
    }

    if (len == 0) {
        free(heap);
        return hit_eof ? SC_INPUT_FAIL : SC_MATCH_FAIL;
    }
    if (!is_c) {
        if (do_alloc) {
            heap[len] = '\0';
        } else if (dst != NULL) {
            dst[len] = '\0';
        }
    }
    if (do_alloc) {
        *arg.p_charpp = heap;
    }
    return SC_OK;
}

struct sc_wrange {
    wchar_t lo;
    wchar_t hi;
};

struct sc_wscanset {
    bool invert;
    bool ascii_only;
    uint8_t ascii_bits[32];
    struct sc_wrange *ranges;
    size_t range_count;
    size_t range_cap;
};

static void sc_wscanset_free(struct sc_wscanset *ws)
{
    free(ws->ranges);
    ws->ranges = NULL;
    ws->range_count = 0;
    ws->range_cap = 0;
}

static bool sc_wscanset_push_range(struct sc_wscanset *ws, wchar_t lo, wchar_t hi)
{
    if (ws->range_count == ws->range_cap) {
        size_t ncap = ws->range_cap == 0 ? 16U : ws->range_cap * 2U;
        struct sc_wrange *grown;

        if (ncap > SIZE_MAX / sizeof(*grown)) {
            return false;
        }
        grown = (struct sc_wrange *)realloc(ws->ranges, ncap * sizeof(*grown));
        if (grown == NULL) {
            return false;
        }
        ws->ranges = grown;
        ws->range_cap = ncap;
    }
    ws->ranges[ws->range_count++] = (struct sc_wrange){.lo = lo, .hi = hi};
    return true;
}

static enum sc_status sc_build_wscanset(
    const char *start,
    bool utf8,
    struct sc_wscanset *ws
)
{
    const char *p = start;
    bool has_non_ascii = false;

    *ws = (struct sc_wscanset){0};
    if (!utf8) {
        ws->ascii_only = true;
        sc_build_scanset(start, ws->ascii_bits);
        return SC_OK;
    }
    if (*p == '^') {
        ++p;
    }
    if (*p == ']') {
        ++p;
    }
    while (*p != '\0' && *p != ']') {
        if ((unsigned char)*p >= 0x80U) {
            has_non_ascii = true;
            break;
        }
        ++p;
    }
    if (!has_non_ascii) {
        ws->ascii_only = true;
        sc_build_scanset(start, ws->ascii_bits);
        return SC_OK;
    }

    p = start;
    if (*p == '^') {
        ws->invert = true;
        ++p;
    }
    /* Decode the scanset into a temporary wchar_t list, then extract ranges. */
    {
        wchar_t *wchars = NULL;
        size_t wcount = 0;
        size_t wcap = 0;
        bool first = true;

        while (*p != '\0') {
            if (!first && *p == ']') {
                break;
            }
            first = false;
            {
                struct micros_mbstate st = {0};
                int32_t wc = 0;
                int mb_err = 0;
                size_t r = micros_mbrtowc_core(&wc, p, strlen(p), &st, true, &mb_err);

                if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                    free(wchars);
                    return SC_FMT_FAIL;
                }
                if (wcount == wcap) {
                    size_t ncap = wcap == 0 ? 16U : wcap * 2U;
                    wchar_t *grown = (wchar_t *)realloc(wchars, ncap * sizeof(*grown));

                    if (grown == NULL) {
                        free(wchars);
                        return SC_MEM_FAIL;
                    }
                    wchars = grown;
                    wcap = ncap;
                }
                wchars[wcount++] = (wchar_t)wc;
                p += r;
            }
        }
        for (size_t i = 0; i < wcount;) {
            if (i + 2U < wcount && wchars[i + 1U] == L'-') {
                if (wchars[i] <= wchars[i + 2U]) {
                    if (!sc_wscanset_push_range(ws, wchars[i], wchars[i + 2U])) {
                        free(wchars);
                        sc_wscanset_free(ws);
                        return SC_MEM_FAIL;
                    }
                } else {
                    if (!sc_wscanset_push_range(ws, wchars[i], wchars[i])
                        || !sc_wscanset_push_range(ws, L'-', L'-')
                        || !sc_wscanset_push_range(ws, wchars[i + 2U], wchars[i + 2U])) {
                        free(wchars);
                        sc_wscanset_free(ws);
                        return SC_MEM_FAIL;
                    }
                }
                i += 3U;
            } else {
                if (!sc_wscanset_push_range(ws, wchars[i], wchars[i])) {
                    free(wchars);
                    sc_wscanset_free(ws);
                    return SC_MEM_FAIL;
                }
                ++i;
            }
        }
        free(wchars);
    }
    return SC_OK;
}

static bool sc_wscanset_has(const struct sc_wscanset *ws, wchar_t wc)
{
    bool found = false;

    for (size_t i = 0; i < ws->range_count; ++i) {
        if (wc >= ws->ranges[i].lo && wc <= ws->ranges[i].hi) {
            found = true;
            break;
        }
    }
    return ws->invert ? !found : found;
}

static enum sc_status sc_scan_wide_str(
    struct sc_in *in,
    const struct sc_spec *sp,
    union sc_arg arg
)
{
    struct sc_wscanset wset = {0};
    bool is_c = (sp->conv == 'c');
    bool is_set = (sp->conv == '[');
    size_t max_items = is_c ? (sp->has_width ? sp->width : 1U)
                            : (sp->has_width ? sp->width : SIZE_MAX);
    bool do_alloc = sp->alloc_m && !sp->suppress;
    wchar_t *dst = (!sp->suppress && !do_alloc) ? arg.p_wcharp : NULL;
    wchar_t *heap = NULL;
    size_t cap = 0;
    size_t wlen = 0;
    bool hit_eof = false;
    struct micros_mbstate st = {0};

    if (is_set) {
        enum sc_status wst = sc_build_wscanset(sp->scanset_start, in->ops->utf8, &wset);

        if (wst != SC_OK) {
            return wst;
        }
    }
    if (sp->conv == 's') {
        sc_skip_ws(in);
    }
    if (do_alloc) {
        size_t init_cap = (is_c && max_items < 64U) ? max_items : 32U;

        if (init_cap == 0) {
            init_cap = 1U;
        }
        if (init_cap > SIZE_MAX / sizeof(wchar_t)) {
            sc_wscanset_free(&wset);
            return SC_MEM_FAIL;
        }
        heap = (wchar_t *)malloc(init_cap * sizeof(wchar_t));
        if (heap == NULL) {
            sc_wscanset_free(&wset);
            return SC_MEM_FAIL;
        }
        cap = init_cap;
    }

    for (;;) {
        int32_t wc = 0;

        if (wlen >= max_items) {
            break;
        }
        if (is_set && !wset.ascii_only) {
            uint8_t raw[4];
            size_t raw_len = 0;
            bool got_char = false;

            while (raw_len < sizeof(raw)) {
                int ch = sc_getc(in);
                char byte;
                int mb_err = 0;
                size_t mrc;

                if (ch == SC_EOF) {
                    hit_eof = true;
                    if (raw_len > 0) {
                        free(heap);
                        sc_wscanset_free(&wset);
                        return SC_ILSEQ_FAIL;
                    }
                    break;
                }
                raw[raw_len++] = (uint8_t)(unsigned char)ch;
                byte = (char)(unsigned char)ch;
                mrc = micros_mbrtowc_core(&wc, &byte, 1U, &st, in->ops->utf8, &mb_err);
                if (mrc == (size_t)-2) {
                    continue;
                }
                if (mrc == (size_t)-1) {
                    free(heap);
                    sc_wscanset_free(&wset);
                    return SC_ILSEQ_FAIL;
                }
                got_char = true;
                break;
            }
            if (!got_char) {
                break;
            }
            if (!sc_wscanset_has(&wset, (wchar_t)wc)) {
                for (size_t k = raw_len; k > 0; --k) {
                    sc_ungetc(in, (int)raw[k - 1U]);
                }
                break;
            }
        } else {
            int ch;
            char byte;
            int mb_err = 0;
            size_t mrc;

            ch = sc_getc(in);
            if (ch == SC_EOF) {
                hit_eof = true;
                if (!micros_mbsinit_core(&st)) {
                    free(heap);
                    sc_wscanset_free(&wset);
                    return SC_ILSEQ_FAIL;
                }
                if (is_c) {
                    free(heap);
                    sc_wscanset_free(&wset);
                    return SC_INPUT_FAIL;
                }
                break;
            }
            if (micros_mbsinit_core(&st)) {
                if (sp->conv == 's' && isspace((unsigned char)ch)) {
                    sc_ungetc(in, ch);
                    break;
                }
                if (is_set && !sc_scanset_has(wset.ascii_bits, (unsigned char)ch)) {
                    sc_ungetc(in, ch);
                    break;
                }
            }
            byte = (char)(unsigned char)ch;
            mrc = micros_mbrtowc_core(&wc, &byte, 1U, &st, in->ops->utf8, &mb_err);
            if (mrc == (size_t)-2) {
                continue;
            }
            if (mrc == (size_t)-1) {
                free(heap);
                sc_wscanset_free(&wset);
                return SC_ILSEQ_FAIL;
            }
        }
        if (do_alloc) {
            size_t need = is_c ? (wlen + 1U) : (wlen + 2U);

            if (need > cap) {
                size_t ncap = cap;
                wchar_t *grown;

                while (ncap < need) {
                    if (ncap > SIZE_MAX / (2U * sizeof(wchar_t))) {
                        ncap = need;
                        break;
                    }
                    ncap *= 2U;
                }
                if (ncap > SIZE_MAX / sizeof(wchar_t)) {
                    free(heap);
                    sc_wscanset_free(&wset);
                    return SC_MEM_FAIL;
                }
                grown = (wchar_t *)realloc(heap, ncap * sizeof(wchar_t));
                if (grown == NULL) {
                    free(heap);
                    sc_wscanset_free(&wset);
                    return SC_MEM_FAIL;
                }
                heap = grown;
                cap = ncap;
            }
            heap[wlen++] = (wchar_t)wc;
        } else if (dst != NULL) {
            dst[wlen++] = (wchar_t)wc;
        } else {
            ++wlen;
        }
    }

    sc_wscanset_free(&wset);
    if (!micros_mbsinit_core(&st)) {
        free(heap);
        return SC_ILSEQ_FAIL;
    }
    if (wlen == 0) {
        free(heap);
        return hit_eof ? SC_INPUT_FAIL : SC_MATCH_FAIL;
    }
    if (!is_c) {
        if (do_alloc) {
            heap[wlen] = L'\0';
        } else if (dst != NULL) {
            dst[wlen] = L'\0';
        }
    }
    if (do_alloc) {
        *arg.p_wcharpp = heap;
    }
    return SC_OK;
}

int micros_scanf_run(
    const struct micros_scanf_ops *ops,
    const char *fmt,
    va_list ap,
    int *err_out
)
{
    struct sc_in in = {.ops = ops, .consumed = 0};
    va_list ap_cur;
    bool uses_pos = false;
    union sc_arg *pos_args = NULL;
    size_t max_pos = 0;
    const char *p = fmt;
    int assigned = 0;
    bool any_conversion = false;
    int result = 0;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ops == NULL || ops->getc_fn == NULL || ops->ungetc_fn == NULL || fmt == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return SC_EOF;
    }
    va_copy(ap_cur, ap);
    if (!sc_prepare_positional(fmt, &ap_cur, &uses_pos, &pos_args, &max_pos, err_out)) {
        va_end(ap_cur);
        return SC_EOF;
    }

    while (*p != '\0') {
        if (isspace((unsigned char)*p)) {
            while (isspace((unsigned char)*p)) {
                ++p;
            }
            sc_skip_ws(&in);
            continue;
        }
        if (*p != '%') {
            int ch = sc_getc(&in);

            if (ch == SC_EOF) {
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            if (ch != (unsigned char)*p) {
                sc_ungetc(&in, ch);
                result = assigned;
                goto done;
            }
            ++p;
            continue;
        }

        ++p;
        {
            struct sc_spec sp;
            enum sc_arg_kind kind;
            union sc_arg arg;
            enum sc_status st = SC_OK;

            if (!sc_parse_spec(p, &sp)) {
                if (err_out != NULL) {
                    *err_out = EINVAL;
                }
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            p = sp.next_fmt;

            if (sp.conv == '%') {
                int ch;

                sc_skip_ws(&in);
                ch = sc_getc(&in);
                if (ch == SC_EOF) {
                    result = any_conversion ? assigned : SC_EOF;
                    goto done;
                }
                if (ch != '%') {
                    sc_ungetc(&in, ch);
                    result = assigned;
                    goto done;
                }
                continue;
            }

            kind = sc_spec_arg_kind(&sp);
            memset(&arg, 0, sizeof(arg));
            if (!sp.suppress) {
                if (kind == SC_ARG_NONE) {
                    if (err_out != NULL) {
                        *err_out = EINVAL;
                    }
                    result = any_conversion ? assigned : SC_EOF;
                    goto done;
                }
                if (uses_pos) {
                    arg = pos_args[sp.pos_index - 1U];
                } else {
                    arg = sc_va_read_arg(&ap_cur, kind);
                }
            }

            if (sp.conv == 'n') {
                if (!sp.suppress) {
                    sc_store_signed(kind, arg, (int64_t)in.consumed);
                }
                continue;
            }

            switch (sp.conv) {
            case 'd':
            case 'i':
            case 'o':
            case 'u':
            case 'x':
            case 'X':
            case 'p':
                st = sc_scan_int(&in, &sp, kind, arg, err_out);
                break;
            case 'a':
            case 'A':
            case 'e':
            case 'E':
            case 'f':
            case 'F':
            case 'g':
            case 'G':
                st = sc_scan_float(&in, &sp, kind, arg, err_out);
                break;
            case 'c':
            case 's':
            case '[':
                if (sp.len_mod == SC_LEN_L) {
                    st = sc_scan_wide_str(&in, &sp, arg);
                } else {
                    st = sc_scan_bytes_str(&in, &sp, arg);
                }
                break;
            default:
                if (err_out != NULL) {
                    *err_out = EINVAL;
                }
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }

            if (st == SC_INPUT_FAIL) {
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            if (st == SC_MEM_FAIL) {
                if (err_out != NULL) {
                    *err_out = ENOMEM;
                }
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            if (st == SC_ILSEQ_FAIL) {
                if (err_out != NULL) {
                    *err_out = EILSEQ;
                }
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            if (st == SC_FMT_FAIL) {
                if (err_out != NULL) {
                    *err_out = EINVAL;
                }
                result = any_conversion ? assigned : SC_EOF;
                goto done;
            }
            if (st == SC_MATCH_FAIL) {
                result = assigned;
                goto done;
            }
            any_conversion = true;
            if (!sp.suppress) {
                ++assigned;
            }
        }
    }
    result = assigned;

done:
    free(pos_args);
    va_end(ap_cur);
    return result;
}
