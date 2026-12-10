#include "lib/posix/posix_fpfmt_core.h"

#include <string.h>

#define FP_BILLION UINT32_C(1000000000)

static bool fp_isspace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool fp_isdigit(char c)
{
    return c >= '0' && c <= '9';
}

static int fp_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char fp_tolower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int fp_clz64(uint64_t x)
{
    int n = 0;

    if (x == 0) return 64;
    if ((x >> 32) == 0) { n += 32; x <<= 32; }
    if ((x >> 48) == 0) { n += 16; x <<= 16; }
    if ((x >> 56) == 0) { n += 8; x <<= 8; }
    if ((x >> 60) == 0) { n += 4; x <<= 4; }
    if ((x >> 62) == 0) { n += 2; x <<= 2; }
    if ((x >> 63) == 0) { n += 1; }
    return n;
}

static void emit_rep(micros_fpfmt_emit_fn emit, void *ctx, char ch, int count)
{
    for (int i = 0; i < count; ++i) {
        emit(ctx, ch);
    }
}

static void emit_str(micros_fpfmt_emit_fn emit, void *ctx, const char *s, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        emit(ctx, s[i]);
    }
}

static void emit_padded(
    micros_fpfmt_emit_fn emit,
    void *ctx,
    const char *prefix,
    size_t plen,
    const char *body,
    size_t blen,
    unsigned int flags,
    int width,
    bool allow_zero_pad
)
{
    int total = (int)(plen + blen);
    int pad = width > total ? width - total : 0;

    if ((flags & MICROS_FPFMT_MINUS) != 0) {
        emit_str(emit, ctx, prefix, plen);
        emit_str(emit, ctx, body, blen);
        emit_rep(emit, ctx, ' ', pad);
    } else if (allow_zero_pad && (flags & MICROS_FPFMT_ZERO) != 0) {
        emit_str(emit, ctx, prefix, plen);
        emit_rep(emit, ctx, '0', pad);
        emit_str(emit, ctx, body, blen);
    } else {
        emit_rep(emit, ctx, ' ', pad);
        emit_str(emit, ctx, prefix, plen);
        emit_str(emit, ctx, body, blen);
    }
}

static void fmt_u32_9(uint32_t v, char out[9])
{
    for (int i = 8; i >= 0; --i) {
        out[i] = (char)('0' + (v % 10U));
        v /= 10U;
    }
}

static size_t fmt_exp_str(int exp10, char exp_ch, char out[16])
{
    size_t pos = 0;
    unsigned int uexp;
    char tmp[12];
    size_t tlen = 0;

    out[pos++] = exp_ch;
    if (exp10 < 0) {
        out[pos++] = '-';
        uexp = (unsigned int)(-exp10);
    } else {
        out[pos++] = '+';
        uexp = (unsigned int)exp10;
    }
    do {
        tmp[tlen++] = (char)('0' + (uexp % 10U));
        uexp /= 10U;
    } while (uexp != 0);
    if (tlen < 2) {
        tmp[tlen++] = '0';
    }
    while (tlen > 0) {
        out[pos++] = tmp[--tlen];
    }
    return pos;
}

static __attribute__((noinline)) void format_hex_float(
    uint64_t sign,
    int raw_exp,
    uint64_t frac,
    bool upper,
    int precision,
    unsigned int flags,
    int width,
    micros_fpfmt_emit_fn emit,
    void *ctx
)
{
    const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char prefix[4];
    size_t plen = 0;
    char body[64];
    size_t blen = 0;
    int exp2;
    uint64_t mant;

    if (sign != 0) {
        prefix[plen++] = '-';
    } else if ((flags & MICROS_FPFMT_PLUS) != 0) {
        prefix[plen++] = '+';
    } else if ((flags & MICROS_FPFMT_SPACE) != 0) {
        prefix[plen++] = ' ';
    }
    prefix[plen++] = '0';
    prefix[plen++] = upper ? 'X' : 'x';

    if (raw_exp == 0 && frac == 0) {
        body[blen++] = '0';
        if (precision > 0 || (flags & MICROS_FPFMT_HASH) != 0) {
            body[blen++] = '.';
        }
        int zextra = precision > 0 ? precision : 0;
        char expbuf[4];

        expbuf[0] = upper ? 'P' : 'p';
        expbuf[1] = '+';
        expbuf[2] = '0';
        int64_t total = (int64_t)plen + (int64_t)blen + (int64_t)zextra + 3;
        int pad = (int64_t)width > total ? (int)((int64_t)width - total) : 0;

        if ((flags & (MICROS_FPFMT_MINUS | MICROS_FPFMT_ZERO)) == 0) emit_rep(emit, ctx, ' ', pad);
        emit_str(emit, ctx, prefix, plen);
        if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) != 0) emit_rep(emit, ctx, '0', pad);
        emit_str(emit, ctx, body, blen);
        emit_rep(emit, ctx, '0', zextra);
        emit_str(emit, ctx, expbuf, 3U);
        if ((flags & MICROS_FPFMT_MINUS) != 0) emit_rep(emit, ctx, ' ', pad);
        return;
    }

    if (raw_exp == 0) {
        int shift = fp_clz64(frac) - 11;

        exp2 = 1 - shift - 1023;
        mant = frac << shift;
    } else {
        exp2 = raw_exp - 1023;
        mant = (UINT64_C(1) << 52) | frac;
    }

    /* mant has bit 52 = 1 (leading hex digit = 1) and 13 hex nibbles below (bits 51..0). */
    int digits = precision;

    if (digits < 0) {
        digits = 13;
        while (digits > 0 && ((mant >> ((13 - digits) * 4)) & 0xfU) == 0) {
            --digits;
        }
    } else if (digits < 13) {
        int drop_bits = (13 - digits) * 4;
        uint64_t half = UINT64_C(1) << (drop_bits - 1);
        uint64_t mask = (UINT64_C(1) << drop_bits) - 1ULL;
        uint64_t rem = mant & mask;
        uint64_t kept = mant >> drop_bits;

        if (rem > half || (rem == half && (kept & 1ULL) != 0)) {
            ++kept;
        }
        mant = kept << drop_bits;
        if (mant >= (UINT64_C(1) << 53)) {
            mant >>= 1;
            ++exp2;
        }
    }

    body[blen++] = hex[(mant >> 52) & 0xfU];
    if (digits > 0 || (flags & MICROS_FPFMT_HASH) != 0) {
        body[blen++] = '.';
    }
    int real_hex = digits < 13 ? digits : 13;

    for (int i = 0; i < real_hex; ++i) {
        body[blen++] = hex[(mant >> ((12 - i) * 4)) & 0xfU];
    }
    int trailing_zeros = digits > 13 ? (digits - 13) : 0;

    char expbuf[16];
    size_t elen = 0;
    unsigned int ue = exp2 < 0 ? (unsigned int)(-exp2) : (unsigned int)exp2;
    char tmp[12];
    size_t tl = 0;

    expbuf[elen++] = upper ? 'P' : 'p';
    expbuf[elen++] = exp2 < 0 ? '-' : '+';
    do {
        tmp[tl++] = (char)('0' + (ue % 10U));
        ue /= 10U;
    } while (ue != 0);
    while (tl > 0) {
        expbuf[elen++] = tmp[--tl];
    }

    int64_t total = (int64_t)plen + (int64_t)blen + (int64_t)trailing_zeros + (int64_t)elen;
    int pad = (int64_t)width > total ? (int)((int64_t)width - total) : 0;

    if ((flags & (MICROS_FPFMT_MINUS | MICROS_FPFMT_ZERO)) == 0) emit_rep(emit, ctx, ' ', pad);
    emit_str(emit, ctx, prefix, plen);
    if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) != 0) emit_rep(emit, ctx, '0', pad);
    emit_str(emit, ctx, body, blen);
    emit_rep(emit, ctx, '0', trailing_zeros);
    emit_str(emit, ctx, expbuf, elen);
    if ((flags & MICROS_FPFMT_MINUS) != 0) emit_rep(emit, ctx, ' ', pad);
}

/*
 * Exact base-10^9 binary64 -> decimal formatter (zero floating-point instructions).
 * Uses a 128-limb uint32_t ring buffer (512 bytes stack) in its own noinline frame.
 */
static __attribute__((noinline)) void format_decimal_float(
    uint64_t sign,
    int raw_exp,
    uint64_t frac,
    char spec,
    int precision,
    unsigned int flags,
    int width,
    micros_fpfmt_emit_fn emit,
    void *ctx
)
{
    uint32_t big[128];
    int a;
    int r;
    int z;
    int e2;
    uint64_t mant;
    bool upper = (spec == 'F' || spec == 'E' || spec == 'G');
    char lspec = fp_tolower(spec);
    int prec = precision < 0 ? 6 : precision;
    char sign_ch = 0;

    if (sign != 0) {
        sign_ch = '-';
    } else if ((flags & MICROS_FPFMT_PLUS) != 0) {
        sign_ch = '+';
    } else if ((flags & MICROS_FPFMT_SPACE) != 0) {
        sign_ch = ' ';
    }

    if (raw_exp == 0 && frac == 0) {
        mant = 0;
        e2 = 0;
    } else if (raw_exp == 0) {
        int shift = fp_clz64(frac) - 11;

        e2 = 1 - shift - 1023 - 52;
        mant = frac << shift;
    } else {
        e2 = raw_exp - 1023 - 52;
        mant = (UINT64_C(1) << 52) | frac;
    }

    /* Place initial 53-bit integer mantissa at r (radix point is after index r).
     * For e2 < 0, mant < 2^53 < 10^16 uses at most 2 limbs (big[1..2]), leaving big[0]
     * for carry and 125 fractional limbs (1,125 digits > 1,074 exact digits of DBL_TRUE_MIN). */
    r = (e2 < 0) ? 2 : 90;
    a = r;
    z = r + 1;
    big[r] = 0;
    if (mant != 0) {
        uint64_t v = mant;

        big[r] = (uint32_t)(v % FP_BILLION);
        v /= FP_BILLION;
        if (v != 0) {
            big[--a] = (uint32_t)(v % FP_BILLION);
            v /= FP_BILLION;
            if (v != 0) {
                big[--a] = (uint32_t)v;
            }
        }
    }

    /* Multiply by 2^e2 if e2 > 0 (chunks of up to 29 bits). */
    while (e2 > 0) {
        int sh = e2 > 29 ? 29 : e2;
        uint64_t carry = 0;

        for (int i = z - 1; i >= a; --i) {
            uint64_t prod = ((uint64_t)big[i] << sh) + carry;

            big[i] = (uint32_t)(prod % FP_BILLION);
            carry = prod / FP_BILLION;
        }
        if (carry != 0 && a > 0) {
            big[--a] = (uint32_t)carry;
        }
        e2 -= sh;
    }

    /* Divide by 2^(-e2) if e2 < 0 (chunks of up to 9 bits so rem * 10^9 fits in uint64_t). */
    while (e2 < 0) {
        int sh = (-e2) > 9 ? 9 : (-e2);
        uint32_t mask = (1U << sh) - 1U;
        uint64_t carry = 0;

        for (int i = a; i < z; ++i) {
            uint32_t cur = big[i];
            uint32_t rem = cur & mask;

            big[i] = (uint32_t)((cur >> sh) + carry);
            carry = ((uint64_t)rem * FP_BILLION) >> sh;
        }
        if (carry != 0) {
            if (z < 128) {
                big[z++] = (uint32_t)carry;
            } else {
                big[127] |= 1U;
            }
        }
        while (a < r && big[a] == 0) {
            ++a;
        }
        while (z > r + 1 && big[z - 1] == 0) {
            --z;
        }
        e2 += sh;
    }

    /* Find the most significant non-zero base-10^9 limb & base-10 exponent. */
    int nz = a;

    while (nz < z && big[nz] == 0) {
        ++nz;
    }
    int exp10 = 0;
    int lead_digits = 1;

    if (nz < z) {
        uint32_t top = big[nz];

        lead_digits = 1;
        for (uint32_t p10 = 10U; p10 <= top && lead_digits < 9; p10 *= 10U) {
            ++lead_digits;
        }
        exp10 = (r - nz) * 9 + (lead_digits - 1);
    }

    /* Resolve %g/%G into %e or %f with trailing-zero stripping unless '#' flag. */
    bool strip_zeros = false;
    char mode = lspec;

    if (lspec == 'g') {
        if (prec == 0) {
            prec = 1;
        }
        if (exp10 < -4 || exp10 >= prec) {
            mode = 'e';
            prec = prec - 1;
        } else {
            mode = 'f';
            prec = prec - 1 - exp10;
        }
        strip_zeros = ((flags & MICROS_FPFMT_HASH) == 0);
    }

    /*
     * Round the base-10^9 representation at `frac_digits_keep` digits after decimal point:
     * - For mode == 'f': keep `prec` digits after radix point (`r`).
     * - For mode == 'e': keep `prec - exp10` digits after radix point (i.e. `prec + 1` sig digits).
     */
    int round_limb;
    int round_digit_in_limb; /* 0 = MSB of limb (10^8 place), 8 = LSB (10^0 place) */
    int64_t keep_after_radix = (mode == 'f') ? (int64_t)prec : ((int64_t)prec - (int64_t)exp10);

    if (nz < z && keep_after_radix <= 1200) {
        if (keep_after_radix < -1200) {
            round_limb = a - 1;
            round_digit_in_limb = 0;
        } else if (keep_after_radix >= 0) {
            round_limb = r + 1 + (int)(keep_after_radix / 9);
            round_digit_in_limb = (int)(keep_after_radix % 9);
        } else {
            int pos_above = (int)(-keep_after_radix);

            round_limb = r - ((pos_above - 1) / 9);
            round_digit_in_limb = 8 - ((pos_above - 1) % 9);
        }

        if (round_limb >= a && round_limb < z) {
            /* Compute rounding divisor `unit` = 10^(8 - round_digit_in_limb) within `round_limb`. */
            /* Wait: `keep_after_radix` means the FIRST DROPPED digit is at (round_limb, round_digit_in_limb)! */
            uint32_t p10 = 1U;

            for (int k = 0; k < 8 - round_digit_in_limb; ++k) {
                p10 *= 10U;
            }
            /* `p10` is the place value of the first dropped digit (1 .. 10^8). */
            uint32_t first_dropped = (big[round_limb] / p10) % 10U;
            bool has_more = (big[round_limb] % p10) != 0;

            for (int k = round_limb + 1; k < z && !has_more; ++k) {
                if (big[k] != 0) {
                    has_more = true;
                }
            }
            /* Determine LSB parity of the last kept digit. */
            uint32_t kept_lsb;

            if (round_digit_in_limb > 0) {
                kept_lsb = (big[round_limb] / (p10 * 10U)) % 10U;
            } else if (round_limb > a) {
                kept_lsb = big[round_limb - 1] % 10U;
            } else {
                kept_lsb = 0;
            }
            bool round_up = first_dropped > 5U
                || (first_dropped == 5U && (has_more || (kept_lsb & 1U) != 0));

            /* Truncate from first dropped digit onward. */
            if (round_digit_in_limb == 0) {
                big[round_limb] = 0;
            } else {
                uint32_t keep_unit = p10 * 10U;

                big[round_limb] = (big[round_limb] / keep_unit) * keep_unit;
            }
            for (int k = round_limb + 1; k < z; ++k) {
                big[k] = 0;
            }

            if (round_up) {
                uint32_t carry = (round_digit_in_limb == 0) ? 1U : 0U;

                if (round_digit_in_limb != 0) {
                    uint32_t s = big[round_limb] + (p10 * 10U);

                    if (s >= FP_BILLION) {
                        big[round_limb] = s - FP_BILLION;
                        carry = 1U;
                    } else {
                        big[round_limb] = s;
                    }
                }
                for (int k = round_limb - 1; k >= a && carry != 0; --k) {
                    uint32_t s = big[k] + carry;

                    if (s >= FP_BILLION) {
                        big[k] = s - FP_BILLION;
                        carry = 1U;
                    } else {
                        big[k] = s;
                        carry = 0;
                    }
                }
                if (carry != 0 && a > 0) {
                    big[--a] = carry;
                }
            }
        } else if (round_limb < a) {
            /* Entire value lies below the rounding point -> rounds to 0. */
            for (int k = a; k < z; ++k) {
                big[k] = 0;
            }
        }

        /* Recompute nz and exp10 after rounding carry! */
        nz = a;
        while (nz < z && big[nz] == 0) {
            ++nz;
        }
        if (nz < z) {
            uint32_t top = big[nz];
            int new_lead = 1;

            for (uint32_t p10 = 10U; p10 <= top && new_lead < 9; p10 *= 10U) {
                ++new_lead;
            }
            int new_exp10 = (r - nz) * 9 + (new_lead - 1);

            if (lspec == 'g' && new_exp10 != exp10) {
                /* Rounding carry bumped exponent (e.g. 9.999 -> 10.00): re-check %g threshold! */
                int orig_g_prec = (precision < 0 ? 6 : (precision == 0 ? 1 : precision));

                exp10 = new_exp10;
                if (exp10 < -4 || exp10 >= orig_g_prec) {
                    mode = 'e';
                    prec = orig_g_prec - 1;
                } else {
                    mode = 'f';
                    prec = orig_g_prec - 1 - exp10;
                }
            } else {
                exp10 = new_exp10;
            }
            lead_digits = new_lead;
        } else {
            exp10 = 0;
            lead_digits = 1;
        }
    }

    /* Emit formatted output for mode == 'f' or mode == 'e'. */
    char sign_buf[2];
    size_t slen = 0;

    if (sign_ch != 0) {
        sign_buf[slen++] = sign_ch;
    }

    if (mode == 'f') {
        /* Integer digits from a..r, fractional digits from r+1.. */
        int int_start = a;

        while (int_start < r && big[int_start] == 0) {
            ++int_start;
        }
        int eff_prec = prec;

        if (strip_zeros && eff_prec > 0) {
            int last_nz_frac = 0;

            for (int d = 0; d < eff_prec; ++d) {
                int li = r + 1 + (d / 9);
                int di = d % 9;
                char tmp9[9];

                if (li >= z) {
                    break;
                }
                fmt_u32_9(big[li], tmp9);
                if (tmp9[di] != '0') {
                    last_nz_frac = d + 1;
                }
            }
            eff_prec = last_nz_frac;
        }

        /* Compute total integer digit count. */
        int int_digits = 1;

        if (int_start <= r && big[int_start] != 0) {
            int first_len = 1;

            for (uint32_t p10 = 10U; p10 <= big[int_start] && first_len < 9; p10 *= 10U) {
                ++first_len;
            }
            int_digits = first_len + (r - int_start) * 9;
        }
        bool show_dot = (eff_prec > 0 || (flags & MICROS_FPFMT_HASH) != 0);
        int64_t total = (int64_t)slen + (int64_t)int_digits + (show_dot ? 1 : 0) + (int64_t)eff_prec;
        int pad = (int64_t)width > total ? (int)((int64_t)width - total) : 0;

        if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) == 0) {
            emit_rep(emit, ctx, ' ', pad);
        }
        emit_str(emit, ctx, sign_buf, slen);
        if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) != 0) {
            emit_rep(emit, ctx, '0', pad);
        }

        /* Integer part */
        if (int_start > r || big[int_start] == 0) {
            emit(ctx, '0');
        } else {
            char tmp9[9];
            int sidx = 0;

            fmt_u32_9(big[int_start], tmp9);
            while (sidx < 8 && tmp9[sidx] == '0') {
                ++sidx;
            }
            emit_str(emit, ctx, tmp9 + sidx, (size_t)(9 - sidx));
            for (int li = int_start + 1; li <= r; ++li) {
                fmt_u32_9(big[li], tmp9);
                emit_str(emit, ctx, tmp9, 9);
            }
        }
        if (show_dot) {
            emit(ctx, '.');
        }
        /* Fractional part */
        int64_t emitted = 0;

        for (int li = r + 1; emitted < (int64_t)eff_prec; ++li) {
            int64_t rem_digits = (int64_t)eff_prec - emitted;
            int take = rem_digits > 9 ? 9 : (int)rem_digits;

            if (li < z) {
                char tmp9[9];

                fmt_u32_9(big[li], tmp9);
                emit_str(emit, ctx, tmp9, (size_t)take);
                emitted += take;
            } else {
                emit_rep(emit, ctx, '0', (int)(eff_prec - (int)emitted));
                break;
            }
        }
        if ((flags & MICROS_FPFMT_MINUS) != 0) {
            emit_rep(emit, ctx, ' ', pad);
        }
        return;
    }

    /* mode == 'e' */
    int eff_prec = prec;
    char expbuf[16];
    size_t elen = fmt_exp_str(exp10, upper ? 'E' : 'e', expbuf);

    if (nz >= z) {
        if (strip_zeros) {
            eff_prec = 0;
        }
        bool show_dot = (eff_prec > 0 || (flags & MICROS_FPFMT_HASH) != 0);
        int64_t total = (int64_t)slen + 1 + (show_dot ? 1 : 0) + (int64_t)eff_prec + (int64_t)elen;
        int pad = (int64_t)width > total ? (int)((int64_t)width - total) : 0;

        if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) == 0) {
            emit_rep(emit, ctx, ' ', pad);
        }
        emit_str(emit, ctx, sign_buf, slen);
        if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) != 0) {
            emit_rep(emit, ctx, '0', pad);
        }
        emit(ctx, '0');
        if (show_dot) emit(ctx, '.');
        emit_rep(emit, ctx, '0', eff_prec);
        emit_str(emit, ctx, expbuf, elen);
        if ((flags & MICROS_FPFMT_MINUS) != 0) {
            emit_rep(emit, ctx, ' ', pad);
        }
        return;
    }

    int start_off_in_nz = 9 - lead_digits;

    if (strip_zeros && eff_prec > 0) {
        int last_nz = 0;

        for (int64_t k = 1; k <= (int64_t)eff_prec; ++k) {
            int64_t flat = (int64_t)start_off_in_nz + k;
            int64_t li = (int64_t)nz + (flat / 9);
            int di = (int)(flat % 9);
            char tmp9[9];

            if (li >= (int64_t)z) {
                break;
            }
            fmt_u32_9(big[li], tmp9);
            if (tmp9[di] != '0') {
                last_nz = (int)k;
            }
        }
        eff_prec = last_nz;
    }
    bool show_dot = (eff_prec > 0 || (flags & MICROS_FPFMT_HASH) != 0);
    int64_t total = (int64_t)slen + 1 + (show_dot ? 1 : 0) + (int64_t)eff_prec + (int64_t)elen;
    int pad = (int64_t)width > total ? (int)((int64_t)width - total) : 0;

    if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) == 0) {
        emit_rep(emit, ctx, ' ', pad);
    }
    emit_str(emit, ctx, sign_buf, slen);
    if ((flags & MICROS_FPFMT_MINUS) == 0 && (flags & MICROS_FPFMT_ZERO) != 0) {
        emit_rep(emit, ctx, '0', pad);
    }

    for (int64_t k = 0; k <= (int64_t)eff_prec; ++k) {
        int64_t flat = (int64_t)start_off_in_nz + k;
        int64_t li = (int64_t)nz + (flat / 9);
        int di = (int)(flat % 9);
        char ch = '0';

        if (li < (int64_t)z) {
            char tmp9[9];

            fmt_u32_9(big[li], tmp9);
            ch = tmp9[di];
        }
        emit(ctx, ch);
        if (k == 0 && show_dot) {
            emit(ctx, '.');
        }
    }
    emit_str(emit, ctx, expbuf, elen);
    if ((flags & MICROS_FPFMT_MINUS) != 0) {
        emit_rep(emit, ctx, ' ', pad);
    }
}

void micros_fpfmt_format_f64(
    uint64_t bits,
    char spec,
    int precision,
    unsigned int flags,
    int width,
    micros_fpfmt_emit_fn emit,
    void *ctx
)
{
    uint64_t sign = bits >> 63;
    int raw_exp = (int)((bits >> 52) & 0x7ffU);
    uint64_t frac = bits & UINT64_C(0x000fffffffffffff);
    bool upper = (spec == 'F' || spec == 'E' || spec == 'G' || spec == 'A');

    if (raw_exp == 0x7ff) {
        char prefix[2];
        size_t plen = 0;
        const char *word;

        if (sign != 0) {
            prefix[plen++] = '-';
        } else if ((flags & MICROS_FPFMT_PLUS) != 0) {
            prefix[plen++] = '+';
        } else if ((flags & MICROS_FPFMT_SPACE) != 0) {
            prefix[plen++] = ' ';
        }
        word = (frac != 0) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        emit_padded(emit, ctx, prefix, plen, word, 3, flags, width, false);
        return;
    }
    if (spec == 'a' || spec == 'A') {
        format_hex_float(sign, raw_exp, frac, upper, precision, flags, width, emit, ctx);
        return;
    }
    format_decimal_float(sign, raw_exp, frac, spec, precision, flags, width, emit, ctx);
}

uint64_t micros_fpfmt_f128_to_f64_bits(uint64_t lo, uint64_t hi)
{
    uint64_t sign = hi >> 63;
    int qexp = (int)((hi >> 48) & 0x7fffU);
    uint64_t frac_hi = hi & UINT64_C(0x0000ffffffffffff);

    if (qexp == 0x7fff) {
        if (frac_hi != 0 || lo != 0) {
            return (sign << 63) | UINT64_C(0x7ff8000000000000);
        }
        return (sign << 63) | UINT64_C(0x7ff0000000000000);
    }
    if (qexp == 0) {
        return sign << 63;
    }
    int dexp = qexp - 16383 + 1023;
    uint64_t sig = (UINT64_C(1) << 62)
        | (frac_hi << 14)
        | (lo >> 50)
        | ((lo & ((UINT64_C(1) << 50) - 1ULL)) != 0 ? 1ULL : 0ULL);

    if (dexp <= 0) {
        int sh = 1 - dexp;

        if (sh >= 64) {
            sig = 1ULL;
        } else {
            uint64_t mask = (UINT64_C(1) << sh) - 1ULL;

            sig = (sig >> sh) | ((sig & mask) != 0 ? 1ULL : 0ULL);
        }
        dexp = 0;
    }
    uint64_t rbits = sig & UINT64_C(0x3ff);
    uint64_t mant = sig >> 10;

    if (rbits > UINT64_C(0x200) || (rbits == UINT64_C(0x200) && (mant & 1ULL) != 0)) {
        ++mant;
        if (dexp == 0 && mant == (UINT64_C(1) << 52)) {
            dexp = 1;
        } else if (mant == (UINT64_C(1) << 53)) {
            mant >>= 1;
            ++dexp;
        }
    }
    if (dexp >= 0x7ff) {
        return (sign << 63) | UINT64_C(0x7ff0000000000000);
    }
    if (dexp == 0) {
        return (sign << 63) | (mant & UINT64_C(0x000fffffffffffff));
    }
    return (sign << 63) | ((uint64_t)dexp << 52) | (mant & UINT64_C(0x000fffffffffffff));
}

void micros_fpfmt_f64_to_f128_bits(uint64_t bits, uint64_t *lo_out, uint64_t *hi_out)
{
    uint64_t sign = bits >> 63;
    int exp = (int)((bits >> 52) & 0x7ffU);
    uint64_t frac = bits & UINT64_C(0x000fffffffffffff);

    if (exp == 0) {
        int e = -1022;

        if (frac == 0) {
            *hi_out = sign << 63;
            *lo_out = 0;
            return;
        }
        while ((frac & (UINT64_C(1) << 52)) == 0) {
            frac <<= 1;
            --e;
        }
        frac &= UINT64_C(0x000fffffffffffff);
        *hi_out = (sign << 63) | ((uint64_t)(e + 16383) << 48) | (frac >> 4);
        *lo_out = frac << 60;
        return;
    }
    if (exp == 0x7ff) {
        if (frac == 0) {
            *hi_out = (sign << 63) | UINT64_C(0x7fff000000000000);
            *lo_out = 0;
        } else {
            *hi_out = (sign << 63) | UINT64_C(0x7fff800000000000) | (frac >> 4);
            *lo_out = frac << 60;
        }
        return;
    }
    *hi_out = (sign << 63) | ((uint64_t)(exp - 1023 + 16383) << 48) | (frac >> 4);
    *lo_out = frac << 60;
}

/* ---------- Pure-integer strtod / strtof ---------- */

static bool ci_match(const char *p, const char *lit)
{
    while (*lit != '\0') {
        if (fp_tolower(*p++) != *lit++) {
            return false;
        }
    }
    return true;
}

enum parsed_fp_kind {
    PARSED_FP_ZERO = 0,
    PARSED_FP_INF = 1,
    PARSED_FP_NAN = 2,
    PARSED_FP_FINITE = 3,
};

struct parsed_fp {
    enum parsed_fp_kind kind;
    uint64_t sign;
    int exp2;
    uint64_t sig63;
    bool sticky;
};

static uint64_t round_pack_f64_from_sig(
    uint64_t sign, int exp2, uint64_t sig63, bool sticky, bool *erange_out, struct micros_fenv_state *env
)
{
    if (sig63 == 0) {
        return sign << 63;
    }
    if (sticky) {
        sig63 |= 1ULL;
    }
    uint32_t prev_ex = env != NULL ? env->excepts : 0U;
    struct micros_fenv_state local = {.round = env != NULL ? env->round : MICROS_FE_TONEAREST, .excepts = 0};
    int exp = exp2 + 1023;
    bool is_tiny = false;

    if (exp <= 0) {
        is_tiny = true;
        int sh = 1 - exp;

        if (sh >= 64) {
            sig63 = sig63 != 0 ? 1ULL : 0ULL;
        } else {
            uint64_t mask = (1ULL << sh) - 1ULL;

            sig63 = (sig63 >> sh) | ((sig63 & mask) != 0 ? 1ULL : 0ULL);
        }
        exp = 0;
    }
    uint64_t rbits = sig63 & UINT64_C(0x3ff);
    uint64_t mant = sig63 >> 10;
    bool inc = false;

    if (rbits != 0) {
        local.excepts |= MICROS_FE_INEXACT;
        switch (local.round) {
        case MICROS_FE_TONEAREST:
            inc = rbits > UINT64_C(0x200) || (rbits == UINT64_C(0x200) && (mant & 1ULL) != 0);
            break;
        case MICROS_FE_UPWARD:
            inc = (sign == 0);
            break;
        case MICROS_FE_DOWNWARD:
            inc = (sign != 0);
            break;
        case MICROS_FE_TOWARDZERO:
        default:
            inc = false;
            break;
        }
    }
    if (inc) {
        ++mant;
        if (exp == 0 && mant == (UINT64_C(1) << 52)) {
            exp = 1;
            is_tiny = false;
        } else if (mant == (UINT64_C(1) << 53)) {
            mant >>= 1;
            ++exp;
        }
    }
    if (is_tiny && rbits != 0) {
        local.excepts |= MICROS_FE_UNDERFLOW;
        if (erange_out != NULL) {
            *erange_out = true;
        }
    }
    if (exp >= 0x7ff) {
        local.excepts |= MICROS_FE_OVERFLOW | MICROS_FE_INEXACT;
        if (erange_out != NULL) {
            *erange_out = true;
        }
        if (env != NULL) {
            env->excepts = prev_ex | local.excepts;
        }
        bool to_inf = (local.round == MICROS_FE_TONEAREST)
            || (local.round == MICROS_FE_UPWARD && sign == 0)
            || (local.round == MICROS_FE_DOWNWARD && sign != 0);

        return (sign << 63) | (to_inf ? UINT64_C(0x7ff0000000000000) : UINT64_C(0x7fefffffffffffff));
    }
    if (env != NULL) {
        env->excepts = prev_ex | local.excepts;
    }
    if (exp == 0) {
        return (sign << 63) | (mant & UINT64_C(0x000fffffffffffff));
    }
    return (sign << 63) | ((uint64_t)exp << 52) | (mant & UINT64_C(0x000fffffffffffff));
}

static uint32_t round_pack_f32_from_sig(
    uint64_t sign, int exp2, uint64_t sig63, bool sticky, bool *erange_out, struct micros_fenv_state *env
)
{
    uint32_t s32 = (uint32_t)(sign & 1ULL);

    if (sig63 == 0) {
        return s32 << 31;
    }
    /* Collapse 63-bit normalized sig63 + sticky into 31-bit normalized sig32 (MSB at bit 30). */
    uint32_t sig32 = (uint32_t)(sig63 >> 32)
        | (((sig63 & UINT64_C(0xffffffff)) != 0 || sticky) ? 1U : 0U);
    uint32_t prev_ex = env != NULL ? env->excepts : 0U;
    struct micros_fenv_state local = {.round = env != NULL ? env->round : MICROS_FE_TONEAREST, .excepts = 0};
    int exp = exp2 + 127;
    bool is_tiny = false;

    if (exp <= 0) {
        is_tiny = true;
        int sh = 1 - exp;

        if (sh >= 32) {
            sig32 = sig32 != 0 ? 1U : 0U;
        } else {
            uint32_t mask = (1U << sh) - 1U;

            sig32 = (sig32 >> sh) | ((sig32 & mask) != 0 ? 1U : 0U);
        }
        exp = 0;
    }
    uint32_t rbits = sig32 & 0x7fU;
    uint32_t mant = sig32 >> 7;
    bool inc = false;

    if (rbits != 0) {
        local.excepts |= MICROS_FE_INEXACT;
        switch (local.round) {
        case MICROS_FE_TONEAREST:
            inc = rbits > 0x40U || (rbits == 0x40U && (mant & 1U) != 0);
            break;
        case MICROS_FE_UPWARD:
            inc = (s32 == 0);
            break;
        case MICROS_FE_DOWNWARD:
            inc = (s32 != 0);
            break;
        case MICROS_FE_TOWARDZERO:
        default:
            inc = false;
            break;
        }
    }
    if (inc) {
        ++mant;
        if (exp == 0 && mant == (1U << 23)) {
            exp = 1;
            is_tiny = false;
        } else if (mant == (1U << 24)) {
            mant >>= 1;
            ++exp;
        }
    }
    if (is_tiny && rbits != 0) {
        local.excepts |= MICROS_FE_UNDERFLOW;
        if (erange_out != NULL) {
            *erange_out = true;
        }
    }
    if (exp >= 0xff) {
        local.excepts |= MICROS_FE_OVERFLOW | MICROS_FE_INEXACT;
        if (erange_out != NULL) {
            *erange_out = true;
        }
        if (env != NULL) {
            env->excepts = prev_ex | local.excepts;
        }
        bool to_inf = (local.round == MICROS_FE_TONEAREST)
            || (local.round == MICROS_FE_UPWARD && s32 == 0)
            || (local.round == MICROS_FE_DOWNWARD && s32 != 0);

        return (s32 << 31) | (to_inf ? UINT32_C(0x7f800000) : UINT32_C(0x7f7fffff));
    }
    if (env != NULL) {
        env->excepts = prev_ex | local.excepts;
    }
    if (exp == 0) {
        return (s32 << 31) | (mant & UINT32_C(0x007fffff));
    }
    return (s32 << 31) | ((uint32_t)exp << 23) | (mant & UINT32_C(0x007fffff));
}

static __attribute__((noinline)) void decimal_digits_to_sig(
    uint64_t sign,
    const uint8_t *digits,
    size_t ndigits,
    int exp10,
    bool extra_sticky,
    struct parsed_fp *out
)
{
    int msb_exp10 = exp10 + (int)ndigits - 1;

    out->sign = sign;
    if (ndigits == 0) {
        out->kind = PARSED_FP_ZERO;
        return;
    }
    if (msb_exp10 > 309) {
        out->kind = PARSED_FP_FINITE;
        out->exp2 = 2000;
        out->sig63 = UINT64_C(1) << 62;
        out->sticky = true;
        return;
    }
    if (msb_exp10 < -326) {
        out->kind = PARSED_FP_FINITE;
        out->exp2 = -2000;
        out->sig63 = UINT64_C(1) << 62;
        out->sticky = true;
        return;
    }

    uint32_t big[96];
    int len = 0;
    size_t pos = 0;
    size_t first_chunk = ndigits % 9U;

    if (first_chunk == 0) {
        first_chunk = 9U;
    }
    while (pos < ndigits && len < 96) {
        size_t chunk = (pos == 0) ? first_chunk : 9U;
        uint32_t val = 0;

        if (pos + chunk > ndigits) {
            chunk = ndigits - pos;
        }
        for (size_t k = 0; k < chunk; ++k) {
            val = val * 10U + digits[pos + k];
        }
        big[len++] = val;
        pos += chunk;
    }

    int exp2 = 0;
    bool sticky = extra_sticky;

    while (exp10 > 0) {
        int step = exp10 > 9 ? 9 : exp10;
        uint32_t mult = 1U;

        for (int k = 0; k < step; ++k) mult *= 10U;
        uint64_t carry = 0;

        for (int i = len - 1; i >= 0; --i) {
            uint64_t prod = (uint64_t)big[i] * mult + carry;

            big[i] = (uint32_t)(prod % FP_BILLION);
            carry = prod / FP_BILLION;
        }
        if (carry != 0 && len < 96) {
            memmove(&big[1], &big[0], (size_t)len * sizeof(uint32_t));
            big[0] = (uint32_t)carry;
            ++len;
        }
        exp10 -= step;
    }

    /*
     * Factor 10^(-step) = 5^(-step) * 2^(-step): divide big by 5^step and decrement exp2 by step.
     * Exact dyadic rationals and IEEE-754 midpoints are exact multiples of 5^(-exp10), so dividing
     * by 5^step preserves zero remainder and never loses low bits or introduces spurious sticky.
     */
    while (exp10 < 0) {
        while (len < 4 || (len == 4 && big[0] < UINT32_C(1000000))) {
            int sh = 29;
            uint64_t carry = 0;

            for (int i = len - 1; i >= 0; --i) {
                uint64_t prod = ((uint64_t)big[i] << sh) + carry;

                big[i] = (uint32_t)(prod % FP_BILLION);
                carry = prod / FP_BILLION;
            }
            if (carry != 0 && len < 96) {
                memmove(&big[1], &big[0], (size_t)len * sizeof(uint32_t));
                big[0] = (uint32_t)carry;
                ++len;
            }
            exp2 -= sh;
        }
        int step = (-exp10) > 9 ? 9 : (-exp10);
        uint32_t div = 1U;

        for (int k = 0; k < step; ++k) div *= 5U;
        uint64_t rem = 0;

        for (int i = 0; i < len; ++i) {
            uint64_t cur = rem * FP_BILLION + big[i];

            big[i] = (uint32_t)(cur / div);
            rem = cur % div;
        }
        if (rem != 0) {
            sticky = true;
        }
        int lead = 0;

        while (lead < len && big[lead] == 0) {
            ++lead;
        }
        if (lead > 0) {
            len -= lead;
            if (len > 0) {
                memmove(&big[0], &big[lead], (size_t)len * sizeof(uint32_t));
            }
        }
        exp2 -= step;
        exp10 += step;
    }

    if (len == 0) {
        out->kind = PARSED_FP_ZERO;
        return;
    }

    for (;;) {
        if (len <= 2 || (len == 3 && big[0] <= 9U)) {
            uint64_t val = 0;
            bool fits63 = true;

            for (int i = 0; i < len; ++i) {
                if (val > (UINT64_MAX - big[i]) / FP_BILLION) {
                    fits63 = false;
                    break;
                }
                val = val * FP_BILLION + big[i];
            }
            if (fits63 && val < (UINT64_C(1) << 63)) {
                if (val == 0) {
                    out->kind = PARSED_FP_ZERO;
                    return;
                }
                int lz = fp_clz64(val);
                int lsh = lz - 1;

                val <<= lsh;
                exp2 += (62 - lsh);
                out->kind = PARSED_FP_FINITE;
                out->exp2 = exp2;
                out->sig63 = val;
                out->sticky = sticky;
                return;
            }
        }
        int sh = (len > 4) ? 29 : 1;
        uint32_t mask = (1U << sh) - 1U;
        uint64_t rem = 0;

        for (int i = 0; i < len; ++i) {
            uint64_t cur = rem * FP_BILLION + big[i];

            big[i] = (uint32_t)(cur >> sh);
            rem = cur & mask;
        }
        if (rem != 0) {
            sticky = true;
        }
        int lead = 0;

        while (lead < len && big[lead] == 0) {
            ++lead;
        }
        if (lead > 0) {
            len -= lead;
            if (len > 0) {
                memmove(&big[0], &big[lead], (size_t)len * sizeof(uint32_t));
            }
        }
        exp2 += sh;
    }
}

static void parse_fp_string(const char *nptr, const char **end_out, struct parsed_fp *out)
{
    const char *p = nptr;
    uint64_t sign = 0;

    out->kind = PARSED_FP_ZERO;
    out->sign = 0;
    out->exp2 = 0;
    out->sig63 = 0;
    out->sticky = false;
    if (nptr == NULL) {
        if (end_out != NULL) *end_out = NULL;
        return;
    }
    while (fp_isspace(*p)) {
        ++p;
    }
    if (*p == '-') {
        sign = 1ULL;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    out->sign = sign;

    if (ci_match(p, "infinity")) {
        if (end_out != NULL) *end_out = p + 8;
        out->kind = PARSED_FP_INF;
        return;
    }
    if (ci_match(p, "inf")) {
        if (end_out != NULL) *end_out = p + 3;
        out->kind = PARSED_FP_INF;
        return;
    }
    if (ci_match(p, "nan")) {
        p += 3;
        if (*p == '(') {
            const char *q = p + 1;

            while (
                (*q >= '0' && *q <= '9')
                || (*q >= 'a' && *q <= 'z')
                || (*q >= 'A' && *q <= 'Z')
                || *q == '_'
            ) {
                ++q;
            }
            if (*q == ')') {
                p = q + 1;
            }
        }
        if (end_out != NULL) *end_out = p;
        out->kind = PARSED_FP_NAN;
        return;
    }

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        const char *q = p + 2;
        uint64_t sig = 0;
        int sig_bits = 0;
        int exp2 = 0;
        bool saw_dot = false;
        bool saw_digit = false;
        bool sticky = false;

        for (;;) {
            if (*q == '.' && !saw_dot) {
                saw_dot = true;
                ++q;
                continue;
            }
            int hv = fp_hexval(*q);

            if (hv < 0) {
                break;
            }
            saw_digit = true;
            ++q;
            if (sig == 0 && hv == 0) {
                if (saw_dot) exp2 -= 4;
                continue;
            }
            if (sig_bits < 60) {
                sig = (sig << 4) | (uint64_t)hv;
                sig_bits += 4;
                if (saw_dot) exp2 -= 4;
            } else {
                if (hv != 0) sticky = true;
                if (!saw_dot) exp2 += 4;
            }
        }
        if (!saw_digit) {
            if (end_out != NULL) *end_out = p + 1;
            return;
        }
        if (*q == 'p' || *q == 'P') {
            const char *ep = q + 1;
            int esign = 1;
            int eval = 0;

            if (*ep == '-') { esign = -1; ++ep; }
            else if (*ep == '+') { ++ep; }
            if (fp_isdigit(*ep)) {
                while (fp_isdigit(*ep)) {
                    if (eval < 100000) {
                        eval = eval * 10 + (*ep - '0');
                    }
                    ++ep;
                }
                exp2 += esign * eval;
                q = ep;
            }
        }
        if (end_out != NULL) *end_out = q;
        if (sig == 0) {
            return;
        }
        int lz = fp_clz64(sig);
        int lsh = lz - 1;

        sig <<= lsh;
        exp2 += (62 - lsh);
        out->kind = PARSED_FP_FINITE;
        out->exp2 = exp2;
        out->sig63 = sig;
        out->sticky = sticky;
        return;
    }

    uint8_t digits[256];
    size_t ndigits = 0;
    int exp10 = 0;
    bool saw_dot = false;
    bool saw_digit = false;
    bool extra_sticky = false;

    for (;;) {
        if (*p == '.' && !saw_dot) {
            saw_dot = true;
            ++p;
            continue;
        }
        if (!fp_isdigit(*p)) {
            break;
        }
        uint8_t d = (uint8_t)(*p - '0');

        saw_digit = true;
        ++p;
        if (ndigits == 0 && d == 0) {
            if (saw_dot) --exp10;
            continue;
        }
        if (ndigits < sizeof(digits)) {
            digits[ndigits++] = d;
            if (saw_dot) --exp10;
        } else {
            if (d != 0) extra_sticky = true;
            if (!saw_dot) ++exp10;
        }
    }
    if (!saw_digit) {
        if (end_out != NULL) *end_out = nptr;
        out->sign = 0;
        return;
    }
    if (*p == 'e' || *p == 'E') {
        const char *ep = p + 1;
        int esign = 1;
        int eval = 0;

        if (*ep == '-') { esign = -1; ++ep; }
        else if (*ep == '+') { ++ep; }
        if (fp_isdigit(*ep)) {
            while (fp_isdigit(*ep)) {
                if (eval < 100000) {
                    eval = eval * 10 + (*ep - '0');
                }
                ++ep;
            }
            exp10 += esign * eval;
            p = ep;
        }
    }
    if (end_out != NULL) *end_out = p;
    if (ndigits == 0) {
        return;
    }
    decimal_digits_to_sig(sign, digits, ndigits, exp10, extra_sticky, out);
}

uint64_t micros_fpfmt_strtod_bits(
    const char *nptr,
    const char **end_out,
    bool *erange_out,
    struct micros_fenv_state *env
)
{
    struct parsed_fp parsed;

    if (erange_out != NULL) {
        *erange_out = false;
    }
    parse_fp_string(nptr, end_out, &parsed);
    if (parsed.kind == PARSED_FP_ZERO) {
        return parsed.sign << 63;
    }
    if (parsed.kind == PARSED_FP_INF) {
        return (parsed.sign << 63) | UINT64_C(0x7ff0000000000000);
    }
    if (parsed.kind == PARSED_FP_NAN) {
        return (parsed.sign << 63) | UINT64_C(0x7ff8000000000000);
    }
    return round_pack_f64_from_sig(parsed.sign, parsed.exp2, parsed.sig63, parsed.sticky, erange_out, env);
}

uint32_t micros_fpfmt_strtof_bits(
    const char *nptr,
    const char **end_out,
    bool *erange_out,
    struct micros_fenv_state *env
)
{
    struct parsed_fp parsed;
    uint32_t s32;

    if (erange_out != NULL) {
        *erange_out = false;
    }
    parse_fp_string(nptr, end_out, &parsed);
    s32 = (uint32_t)(parsed.sign & 1ULL);
    if (parsed.kind == PARSED_FP_ZERO) {
        return s32 << 31;
    }
    if (parsed.kind == PARSED_FP_INF) {
        return (s32 << 31) | UINT32_C(0x7f800000);
    }
    if (parsed.kind == PARSED_FP_NAN) {
        return (s32 << 31) | UINT32_C(0x7fc00000);
    }
    return round_pack_f32_from_sig(parsed.sign, parsed.exp2, parsed.sig63, parsed.sticky, erange_out, env);
}
