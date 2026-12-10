#include "lib/posix/posix_core.h"
#include "lib/posix/posix_fpfmt_core.h"

#include <limits.h>
#include <string.h>

struct pf_out {
    char *buf;
    size_t cap;
    size_t pos;
};

static void pf_putc(struct pf_out *out, char c)
{
    if (out->cap > 0 && out->pos + 1 < out->cap) {
        out->buf[out->pos] = c;
    }
    ++out->pos;
}

static void pf_fp_emit(void *ctx, char c)
{
    pf_putc((struct pf_out *)ctx, c);
}

static void pf_pad(struct pf_out *out, char c, int count)
{
    while (count > 0) {
        pf_putc(out, c);
        --count;
    }
}

static size_t pf_uint_to_buf(uint64_t val, unsigned int base, bool upper, char tmp[32])
{
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    size_t n = 0;

    if (val == 0) {
        tmp[n++] = '0';
        return n;
    }
    while (val != 0 && n < 32) {
        tmp[n++] = digits[val % base];
        val /= base;
    }
    return n;
}

int micros_posix_vsnprintf_ex(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap,
    bool write_n
)
{
    struct pf_out out = {.buf = dst, .cap = size, .pos = 0};
    const char *p = fmt;

    if (fmt == NULL) {
        return -1;
    }
    while (*p != '\0') {
        bool left = false;
        bool plus = false;
        bool space = false;
        bool zero = false;
        bool alt = false;
        int width = 0;
        int prec = -1;
        int len_mod = 0; /* -2=hh, -1=h, 0=none, 1=l, 2=ll/z/t/j */
        char spec;

        if (*p != '%') {
            pf_putc(&out, *p++);
            continue;
        }
        ++p;
        for (;;) {
            if (*p == '-') {
                left = true;
            } else if (*p == '+') {
                plus = true;
            } else if (*p == ' ') {
                space = true;
            } else if (*p == '0') {
                zero = true;
            } else if (*p == '#') {
                alt = true;
            } else {
                break;
            }
            ++p;
        }
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                left = true;
                width = width == (-2147483647 - 1) ? 0 : -width;
            }
            ++p;
        } else {
            while (*p >= '0' && *p <= '9') {
                int digit = *p - '0';

                if (width > (2147483647 - digit) / 10) {
                    width = 2147483647;
                } else {
                    width = width * 10 + digit;
                }
                ++p;
            }
        }
        if (*p == '.') {
            ++p;
            prec = 0;
            if (*p == '*') {
                prec = va_arg(ap, int);
                if (prec < 0) {
                    prec = -1;
                }
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') {
                    int digit = *p - '0';

                    if (prec > (2147483647 - digit) / 10) {
                        prec = 2147483647;
                    } else {
                        prec = prec * 10 + digit;
                    }
                    ++p;
                }
            }
        }
        if (*p == 'h') {
            ++p;
            if (*p == 'h') {
                len_mod = -2;
                ++p;
            } else {
                len_mod = -1;
            }
        } else if (*p == 'l') {
            ++p;
            if (*p == 'l') {
                len_mod = 2;
                ++p;
            } else {
                len_mod = 1;
            }
        } else if (*p == 'z') {
            len_mod = 3;
            ++p;
        } else if (*p == 't') {
            len_mod = 4;
            ++p;
        } else if (*p == 'j') {
            len_mod = 5;
            ++p;
        } else if (*p == 'L') {
            len_mod = 6;
            ++p;
        }
        spec = *p;
        if (spec == '\0') {
            break;
        }
        ++p;

        if (spec == '%') {
            pf_putc(&out, '%');
        } else if (spec == 'c') {
            char ch = (char)va_arg(ap, int);

            if (!left && width > 1) {
                pf_pad(&out, ' ', width - 1);
            }
            pf_putc(&out, ch);
            if (left && width > 1) {
                pf_pad(&out, ' ', width - 1);
            }
        } else if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            size_t slen = 0;
            int pad;

            if (s == NULL) {
                s = "(null)";
            }
            while (s[slen] != '\0' && (prec < 0 || slen < (size_t)prec)) {
                ++slen;
            }
            pad = width > (int)slen ? width - (int)slen : 0;
            if (!left) {
                pf_pad(&out, ' ', pad);
            }
            for (size_t i = 0; i < slen; ++i) {
                pf_putc(&out, s[i]);
            }
            if (left) {
                pf_pad(&out, ' ', pad);
            }
        } else if (
            spec == 'd' || spec == 'i' || spec == 'u'
            || spec == 'o' || spec == 'x' || spec == 'X' || spec == 'p'
        ) {
            bool is_signed = (spec == 'd' || spec == 'i');
            bool neg = false;
            unsigned int base = 10;
            bool upper = (spec == 'X');
            uint64_t uval = 0;
            char digits[32];
            size_t dlen;
            const char *prefix = "";
            size_t plen = 0;
            int zeros;
            int pad;

            if (spec == 'o') {
                base = 8;
            } else if (spec == 'x' || spec == 'X' || spec == 'p') {
                base = 16;
            }
            if (spec == 'p') {
                uval = (uint64_t)(uintptr_t)va_arg(ap, void *);
                alt = true;
            } else if (is_signed) {
                int64_t sval;

                if (len_mod == 5) {
                    sval = (int64_t)va_arg(ap, intmax_t);
                } else if (len_mod == 4) {
                    sval = (int64_t)va_arg(ap, ptrdiff_t);
                } else if (len_mod == 3) {
                    sval = (int64_t)va_arg(ap, ptrdiff_t);
                } else if (len_mod == 2) {
                    sval = (int64_t)va_arg(ap, long long);
                } else if (len_mod == 1) {
                    sval = (int64_t)va_arg(ap, long);
                } else if (len_mod == -1) {
                    sval = (int64_t)(short)va_arg(ap, int);
                } else if (len_mod == -2) {
                    sval = (int64_t)(signed char)va_arg(ap, int);
                } else {
                    sval = (int64_t)va_arg(ap, int);
                }
                if (sval < 0) {
                    neg = true;
                    uval = (uint64_t)(-(sval + 1)) + 1U;
                } else {
                    uval = (uint64_t)sval;
                }
            } else {
                if (len_mod == 5) {
                    uval = (uint64_t)va_arg(ap, uintmax_t);
                } else if (len_mod == 4) {
                    uval = (uint64_t)(size_t)va_arg(ap, ptrdiff_t);
                } else if (len_mod == 3) {
                    uval = (uint64_t)va_arg(ap, size_t);
                } else if (len_mod == 2) {
                    uval = (uint64_t)va_arg(ap, unsigned long long);
                } else if (len_mod == 1) {
                    uval = (uint64_t)va_arg(ap, unsigned long);
                } else if (len_mod == -1) {
                    uval = (uint64_t)(unsigned short)va_arg(ap, unsigned int);
                } else if (len_mod == -2) {
                    uval = (uint64_t)(unsigned char)va_arg(ap, unsigned int);
                } else {
                    uval = (uint64_t)va_arg(ap, unsigned int);
                }
            }
            if (uval == 0 && prec == 0 && !(alt && spec == 'o')) {
                dlen = 0;
            } else {
                dlen = pf_uint_to_buf(uval, base, upper, digits);
            }
            if (neg) {
                prefix = "-";
                plen = 1;
            } else if (is_signed && plus) {
                prefix = "+";
                plen = 1;
            } else if (is_signed && space) {
                prefix = " ";
                plen = 1;
            } else if (spec == 'p' || (alt && uval != 0 && (spec == 'x' || spec == 'X'))) {
                prefix = upper ? "0X" : "0x";
                plen = 2;
            } else if (
                alt
                && spec == 'o'
                && prec <= (int)dlen
                && (dlen == 0 || digits[dlen - 1] != '0')
            ) {
                prefix = "0";
                plen = 1;
            }
            zeros = prec > (int)dlen ? prec - (int)dlen : 0;
            if (zero && !left && prec < 0) {
                int total_so_far = (int)(plen + dlen);

                if (width > total_so_far) {
                    zeros = width - total_so_far;
                }
            }
            pad = width - (int)(plen + (size_t)zeros + dlen);
            if (pad < 0) {
                pad = 0;
            }
            if (!left) {
                pf_pad(&out, ' ', pad);
            }
            for (size_t i = 0; i < plen; ++i) {
                pf_putc(&out, prefix[i]);
            }
            pf_pad(&out, '0', zeros);
            for (size_t i = dlen; i > 0; --i) {
                pf_putc(&out, digits[i - 1]);
            }
            if (left) {
                pf_pad(&out, ' ', pad);
            }
        } else if (
            spec == 'f' || spec == 'F' || spec == 'e' || spec == 'E'
            || spec == 'g' || spec == 'G' || spec == 'a' || spec == 'A'
        ) {
            uint64_t bits = 0;
            unsigned int fp_flags = 0;

            if (len_mod == 6) {
                long double ld = va_arg(ap, long double);
#if defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ == 113
                uint64_t raw128[2];

                memcpy(raw128, &ld, sizeof(raw128));
                bits = micros_fpfmt_f128_to_f64_bits(raw128[0], raw128[1]);
#else
                double dval = (double)ld;

                memcpy(&bits, &dval, sizeof(bits));
#endif
            } else {
                double dval = va_arg(ap, double);

                memcpy(&bits, &dval, sizeof(bits));
            }
            if (left) fp_flags |= MICROS_FPFMT_MINUS;
            if (plus) fp_flags |= MICROS_FPFMT_PLUS;
            if (space) fp_flags |= MICROS_FPFMT_SPACE;
            if (alt) fp_flags |= MICROS_FPFMT_HASH;
            if (zero) fp_flags |= MICROS_FPFMT_ZERO;
            micros_fpfmt_format_f64(bits, spec, prec, fp_flags, width, pf_fp_emit, &out);
        } else if (spec == 'n') {
            if (len_mod == 5) {
                intmax_t *np = va_arg(ap, intmax_t *);
                if (write_n) *np = (intmax_t)out.pos;
            } else if (len_mod == 4 || len_mod == 3) {
                ptrdiff_t *np = va_arg(ap, ptrdiff_t *);
                if (write_n) *np = (ptrdiff_t)out.pos;
            } else if (len_mod == 2) {
                long long *np = va_arg(ap, long long *);
                if (write_n) *np = (long long)out.pos;
            } else if (len_mod == 1) {
                long *np = va_arg(ap, long *);
                if (write_n) *np = (long)out.pos;
            } else if (len_mod == -1) {
                short *np = va_arg(ap, short *);
                if (write_n) *np = (short)out.pos;
            } else if (len_mod == -2) {
                signed char *np = va_arg(ap, signed char *);
                if (write_n) *np = (signed char)out.pos;
            } else {
                int *np = va_arg(ap, int *);
                if (write_n) *np = (int)out.pos;
            }
        } else {
            pf_putc(&out, '%');
            pf_putc(&out, spec);
        }
    }
    if (out.cap > 0) {
        size_t nul = out.pos < out.cap ? out.pos : out.cap - 1U;

        out.buf[nul] = '\0';
    }
    if (out.pos > (size_t)INT_MAX) {
        return -1;
    }
    return (int)out.pos;
}

int micros_posix_vsnprintf(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap
)
{
    return micros_posix_vsnprintf_ex(dst, size, fmt, ap, true);
}

int micros_posix_snprintf(char *restrict dst, size_t size, const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = micros_posix_vsnprintf(dst, size, fmt, ap);
    va_end(ap);
    return ret;
}
