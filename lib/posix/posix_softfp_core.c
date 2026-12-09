#include "lib/posix/posix_softfp_core.h"

#include <stddef.h>

#define F64_SIGN_MASK UINT64_C(0x8000000000000000)
#define F64_EXP_MASK UINT64_C(0x7ff0000000000000)
#define F64_FRAC_MASK UINT64_C(0x000fffffffffffff)
#define F64_IMPLICIT UINT64_C(0x0010000000000000)
#define F64_QNAN_BIT UINT64_C(0x0008000000000000)
#define F64_INF UINT64_C(0x7ff0000000000000)
#define F64_QNAN UINT64_C(0x7ff8000000000000)
#define F64_MAX_MAG UINT64_C(0x7fefffffffffffff)

#define F32_SIGN_MASK UINT32_C(0x80000000)
#define F32_EXP_MASK UINT32_C(0x7f800000)
#define F32_FRAC_MASK UINT32_C(0x007fffff)
#define F32_IMPLICIT UINT32_C(0x00800000)
#define F32_QNAN_BIT UINT32_C(0x00400000)
#define F32_INF UINT32_C(0x7f800000)
#define F32_QNAN UINT32_C(0x7fc00000)
#define F32_MAX_MAG UINT32_C(0x7f7fffff)

static uint32_t env_round(const struct micros_fenv_state *env)
{
    return env != NULL ? env->round : MICROS_FE_TONEAREST;
}

static void env_raise(struct micros_fenv_state *env, uint32_t flags)
{
    if (env != NULL) {
        env->excepts |= (flags & MICROS_FE_ALL_EXCEPT);
    }
}

static int clz64(uint64_t x)
{
    int n = 0;

    if (x == 0) {
        return 64;
    }
    if ((x >> 32) == 0) { n += 32; x <<= 32; }
    if ((x >> 48) == 0) { n += 16; x <<= 16; }
    if ((x >> 56) == 0) { n += 8; x <<= 8; }
    if ((x >> 60) == 0) { n += 4; x <<= 4; }
    if ((x >> 62) == 0) { n += 2; x <<= 2; }
    if ((x >> 63) == 0) { n += 1; }
    return n;
}

static int clz32(uint32_t x)
{
    int n = 0;

    if (x == 0) {
        return 32;
    }
    if ((x >> 16) == 0) { n += 16; x <<= 16; }
    if ((x >> 24) == 0) { n += 8; x <<= 8; }
    if ((x >> 28) == 0) { n += 4; x <<= 4; }
    if ((x >> 30) == 0) { n += 2; x <<= 2; }
    if ((x >> 31) == 0) { n += 1; }
    return n;
}

static uint64_t rshift_sticky_u64(uint64_t val, int shift)
{
    if (shift <= 0) {
        return val;
    }
    if (shift >= 64) {
        return val != 0 ? 1ULL : 0ULL;
    }
    uint64_t lost_mask = (1ULL << shift) - 1ULL;

    return (val >> shift) | ((val & lost_mask) != 0 ? 1ULL : 0ULL);
}

static uint32_t rshift_sticky_u32(uint32_t val, int shift)
{
    if (shift <= 0) {
        return val;
    }
    if (shift >= 32) {
        return val != 0 ? 1U : 0U;
    }
    uint32_t lost_mask = (1U << shift) - 1U;

    return (val >> shift) | ((val & lost_mask) != 0 ? 1U : 0U);
}

static void mul64_128(uint64_t a, uint64_t b, uint64_t *hi_out, uint64_t *lo_out)
{
    uint64_t a0 = a & UINT64_C(0xffffffff);
    uint64_t a1 = a >> 32;
    uint64_t b0 = b & UINT64_C(0xffffffff);
    uint64_t b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & UINT64_C(0xffffffff)) + (p10 & UINT64_C(0xffffffff));
    uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    uint64_t lo = (p00 & UINT64_C(0xffffffff)) | (mid << 32);

    *hi_out = hi;
    *lo_out = lo;
}

static void add128(uint64_t a_hi, uint64_t a_lo, uint64_t b_hi, uint64_t b_lo, uint64_t *hi, uint64_t *lo)
{
    uint64_t r_lo = a_lo + b_lo;
    uint64_t carry = r_lo < a_lo ? 1ULL : 0ULL;

    *hi = a_hi + b_hi + carry;
    *lo = r_lo;
}

static void sub128(uint64_t a_hi, uint64_t a_lo, uint64_t b_hi, uint64_t b_lo, uint64_t *hi, uint64_t *lo)
{
    uint64_t r_lo = a_lo - b_lo;
    uint64_t borrow = a_lo < b_lo ? 1ULL : 0ULL;

    *hi = a_hi - b_hi - borrow;
    *lo = r_lo;
}

static void rshift_sticky_u128(uint64_t *hi, uint64_t *lo, int shift)
{
    if (shift <= 0) {
        return;
    }
    if (shift >= 128) {
        uint64_t any = (*hi | *lo) != 0 ? 1ULL : 0ULL;

        *hi = 0;
        *lo = any;
        return;
    }
    if (shift >= 64) {
        int s = shift - 64;
        uint64_t lost = *lo;

        if (s > 0) {
            lost |= (*hi & ((1ULL << s) - 1ULL));
        }
        *lo = (*hi >> s) | (lost != 0 ? 1ULL : 0ULL);
        *hi = 0;
        return;
    }
    uint64_t lost = *lo & ((1ULL << shift) - 1ULL);

    *lo = (*lo >> shift) | (*hi << (64 - shift)) | (lost != 0 ? 1ULL : 0ULL);
    *hi >>= shift;
}

static void lshift_u128(uint64_t *hi, uint64_t *lo, int shift)
{
    if (shift <= 0) {
        return;
    }
    if (shift >= 128) {
        *hi = 0;
        *lo = 0;
        return;
    }
    if (shift >= 64) {
        *hi = *lo << (shift - 64);
        *lo = 0;
        return;
    }
    *hi = (*hi << shift) | (*lo >> (64 - shift));
    *lo <<= shift;
}

/* ---------- Binary64 helpers ---------- */

static bool f64_is_nan(uint64_t a)
{
    return (a & F64_EXP_MASK) == F64_EXP_MASK && (a & F64_FRAC_MASK) != 0;
}

static bool f64_is_snan(uint64_t a)
{
    return f64_is_nan(a) && (a & F64_QNAN_BIT) == 0;
}

static bool f64_is_inf(uint64_t a)
{
    return (a & ~F64_SIGN_MASK) == F64_INF;
}

static bool f64_is_zero(uint64_t a)
{
    return (a & ~F64_SIGN_MASK) == 0;
}

static uint64_t f64_propagate_nan(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    if (f64_is_snan(a) || f64_is_snan(b)) {
        env_raise(env, MICROS_FE_INVALID);
    }
    if (f64_is_nan(a)) {
        return a | F64_QNAN_BIT;
    }
    return b | F64_QNAN_BIT;
}

static void f64_unpack(uint64_t a, uint64_t *sign, int *exp, uint64_t *mant)
{
    int raw_exp = (int)((a >> 52) & 0x7ffU);
    uint64_t frac = a & F64_FRAC_MASK;

    *sign = a >> 63;
    if (raw_exp == 0) {
        if (frac == 0) {
            *exp = 0;
            *mant = 0;
        } else {
            int shift = clz64(frac) - 11;

            *exp = 1 - shift;
            *mant = frac << shift;
        }
    } else {
        *exp = raw_exp;
        *mant = F64_IMPLICIT | frac;
    }
}

/*
 * Pack a binary64 result.
 * `sig` has implicit 1 at bit 62 (when non-zero & normalized), with 53 significant bits
 * in bits 62..10 and 10 rounding/sticky bits in bits 9..0.
 */
static uint64_t f64_round_pack(
    struct micros_fenv_state *env, uint64_t sign, int exp, uint64_t sig
)
{
    uint32_t rm = env_round(env);
    bool is_tiny = false;

    if (sig == 0) {
        return sign << 63;
    }
    if (exp <= 0) {
        is_tiny = true;
        sig = rshift_sticky_u64(sig, 1 - exp);
        exp = 0;
    }
    uint64_t round_bits = sig & UINT64_C(0x3ff);
    uint64_t mant = sig >> 10;
    bool inc = false;

    if (round_bits != 0) {
        env_raise(env, MICROS_FE_INEXACT);
        switch (rm) {
        case MICROS_FE_TONEAREST:
            inc = round_bits > UINT64_C(0x200)
                || (round_bits == UINT64_C(0x200) && (mant & 1ULL) != 0);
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
        if (exp == 0 && mant == F64_IMPLICIT) {
            exp = 1;
            is_tiny = false;
        } else if (mant == (F64_IMPLICIT << 1)) {
            mant >>= 1;
            ++exp;
        }
    }
    if (is_tiny && round_bits != 0) {
        env_raise(env, MICROS_FE_UNDERFLOW);
    }
    if (exp >= 0x7ff) {
        env_raise(env, MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        bool to_inf = (rm == MICROS_FE_TONEAREST)
            || (rm == MICROS_FE_UPWARD && sign == 0)
            || (rm == MICROS_FE_DOWNWARD && sign != 0);

        return (sign << 63) | (to_inf ? F64_INF : F64_MAX_MAG);
    }
    if (exp == 0) {
        return (sign << 63) | (mant & F64_FRAC_MASK);
    }
    return (sign << 63) | ((uint64_t)exp << 52) | (mant & F64_FRAC_MASK);
}

uint64_t micros_sfp_f64_round_pack(
    uint64_t sign, int exp, uint64_t sig, struct micros_fenv_state *env
)
{
    return f64_round_pack(env, sign, exp, sig);
}

static uint64_t f64_norm_round_pack(
    struct micros_fenv_state *env, uint64_t sign, int exp, uint64_t sig
)
{
    if (sig == 0) {
        return sign << 63;
    }
    int lz = clz64(sig);
    int shift = lz - 1;

    if (shift > 0) {
        sig <<= shift;
        exp -= shift;
    } else if (shift < 0) {
        sig = rshift_sticky_u64(sig, -shift);
        exp += -shift;
    }
    return f64_round_pack(env, sign, exp, sig);
}

uint64_t micros_sfp_f64_add(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    uint64_t sa = a >> 63;
    uint64_t sb = b >> 63;

    if (f64_is_nan(a) || f64_is_nan(b)) {
        return f64_propagate_nan(a, b, env);
    }
    if (f64_is_inf(a) || f64_is_inf(b)) {
        if (f64_is_inf(a) && f64_is_inf(b) && sa != sb) {
            env_raise(env, MICROS_FE_INVALID);
            return F64_QNAN;
        }
        return f64_is_inf(a) ? a : b;
    }
    if (f64_is_zero(a) && f64_is_zero(b)) {
        if (sa == sb) {
            return a;
        }
        return env_round(env) == MICROS_FE_DOWNWARD ? F64_SIGN_MASK : 0ULL;
    }
    if (f64_is_zero(a)) {
        return b;
    }
    if (f64_is_zero(b)) {
        return a;
    }

    int ea;
    int eb;
    uint64_t ma;
    uint64_t mb;

    f64_unpack(a, &sa, &ea, &ma);
    f64_unpack(b, &sb, &eb, &mb);

    /* Place implicit 1 at bit 62 (shift left by 10). */
    uint64_t siga = ma << 10;
    uint64_t sigb = mb << 10;

    if (ea < eb || (ea == eb && siga < sigb)) {
        uint64_t ts = sa; sa = sb; sb = ts;
        int te = ea; ea = eb; eb = te;
        uint64_t tm = siga; siga = sigb; sigb = tm;
    }
    int diff = ea - eb;

    sigb = rshift_sticky_u64(sigb, diff);
    if (sa == sb) {
        uint64_t sum = siga + sigb;

        if ((sum & F64_SIGN_MASK) != 0) {
            sum = rshift_sticky_u64(sum, 1);
            ++ea;
        }
        return f64_round_pack(env, sa, ea, sum);
    }
    uint64_t res = siga - sigb;

    if (res == 0) {
        return env_round(env) == MICROS_FE_DOWNWARD ? F64_SIGN_MASK : 0ULL;
    }
    return f64_norm_round_pack(env, sa, ea, res);
}

uint64_t micros_sfp_f64_sub(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    if (f64_is_nan(a) || f64_is_nan(b)) {
        return f64_propagate_nan(a, b, env);
    }
    return micros_sfp_f64_add(a, b ^ F64_SIGN_MASK, env);
}

uint64_t micros_sfp_f64_mul(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    uint64_t sign = (a ^ b) >> 63;

    if (f64_is_nan(a) || f64_is_nan(b)) {
        return f64_propagate_nan(a, b, env);
    }
    if (f64_is_inf(a) || f64_is_inf(b)) {
        if (f64_is_zero(a) || f64_is_zero(b)) {
            env_raise(env, MICROS_FE_INVALID);
            return F64_QNAN;
        }
        return (sign << 63) | F64_INF;
    }
    if (f64_is_zero(a) || f64_is_zero(b)) {
        return sign << 63;
    }

    uint64_t sa;
    uint64_t sb;
    int ea;
    int eb;
    uint64_t ma;
    uint64_t mb;
    uint64_t hi;
    uint64_t lo;

    f64_unpack(a, &sa, &ea, &ma);
    f64_unpack(b, &sb, &eb, &mb);

    /* (ma << 11) * (mb << 11): product has 2 bits in [127..126] -> hi bit 63 or 62. */
    mul64_128(ma << 11, mb << 11, &hi, &lo);
    if (lo != 0) {
        hi |= 1ULL;
    }
    int exp = ea + eb - 1023;

    if ((hi & F64_SIGN_MASK) != 0) {
        hi = rshift_sticky_u64(hi, 1);
        ++exp;
    }
    return f64_round_pack(env, sign, exp, hi);
}

uint64_t micros_sfp_f64_div(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    uint64_t sign = (a ^ b) >> 63;

    if (f64_is_nan(a) || f64_is_nan(b)) {
        return f64_propagate_nan(a, b, env);
    }
    if (f64_is_inf(a)) {
        if (f64_is_inf(b)) {
            env_raise(env, MICROS_FE_INVALID);
            return F64_QNAN;
        }
        return (sign << 63) | F64_INF;
    }
    if (f64_is_inf(b)) {
        return sign << 63;
    }
    if (f64_is_zero(b)) {
        if (f64_is_zero(a)) {
            env_raise(env, MICROS_FE_INVALID);
            return F64_QNAN;
        }
        env_raise(env, MICROS_FE_DIVBYZERO);
        return (sign << 63) | F64_INF;
    }
    if (f64_is_zero(a)) {
        return sign << 63;
    }

    uint64_t sa;
    uint64_t sb;
    int ea;
    int eb;
    uint64_t ma;
    uint64_t mb;

    f64_unpack(a, &sa, &ea, &ma);
    f64_unpack(b, &sb, &eb, &mb);

    int exp = ea - eb + 1023;

    if (ma < mb) {
        ma <<= 1;
        --exp;
    }
    /* Produce 55 quotient bits (bit 54 = implicit 1, bits 1..0 = guard/round) + sticky. */
    uint64_t q = 0;
    uint64_t rem = ma;

    for (int i = 0; i < 55; ++i) {
        q <<= 1;
        if (rem >= mb) {
            rem -= mb;
            q |= 1ULL;
        }
        rem <<= 1;
    }
    uint64_t sig = (q << 8) | (rem != 0 ? 1ULL : 0ULL);

    return f64_round_pack(env, sign, exp, sig);
}

uint64_t micros_sfp_f64_sqrt(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign = a >> 63;

    if (f64_is_nan(a)) {
        return f64_propagate_nan(a, a, env);
    }
    if (f64_is_zero(a)) {
        return a;
    }
    if (sign != 0) {
        env_raise(env, MICROS_FE_INVALID);
        return F64_QNAN;
    }
    if (f64_is_inf(a)) {
        return a;
    }

    int ea;
    uint64_t ma;

    f64_unpack(a, &sign, &ea, &ma);
    int unb = ea - 1023;

    if ((unb & 1) != 0) {
        ma <<= 1;
        --unb;
    }
    int exp = (unb / 2) + 1023;

    /*
     * Exact bit-by-bit integer sqrt:
     * Align initial radicand so bit 52 (or 53) sits at bit 108 (rem_hi bit 44 / 45)
     * and evaluate 55 2-bit groups using a 128-bit remainder pair.
     */
    uint64_t root = 0;
    uint64_t rem_hi = ma >> 8;
    uint64_t rem_lo = ma << 56;
    uint64_t rem = 0;

    for (int i = 0; i < 55; ++i) {
        uint64_t top2 = (rem_hi >> 44) & 3ULL;

        rem_hi = ((rem_hi & ((1ULL << 44) - 1ULL)) << 2) | (rem_lo >> 62);
        rem_lo <<= 2;
        rem = (rem << 2) | top2;
        uint64_t trial = (root << 2) | 1ULL;

        root <<= 1;
        if (rem >= trial) {
            rem -= trial;
            root |= 1ULL;
        }
    }
    uint64_t sig = (root << 8) | (rem != 0 ? 1ULL : 0ULL);

    return f64_round_pack(env, 0, exp, sig);
}

uint64_t micros_sfp_f64_fma(uint64_t a, uint64_t b, uint64_t c, struct micros_fenv_state *env)
{
    uint64_t psign = (a ^ b) >> 63;
    uint64_t csign = c >> 63;

    if (f64_is_nan(a) || f64_is_nan(b) || f64_is_nan(c)) {
        if (f64_is_snan(a) || f64_is_snan(b) || f64_is_snan(c)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        /* IEEE-754: (Inf * 0) + qNaN may raise FE_INVALID. */
        if ((f64_is_inf(a) && f64_is_zero(b)) || (f64_is_zero(a) && f64_is_inf(b))) {
            env_raise(env, MICROS_FE_INVALID);
        }
        if (f64_is_nan(a)) return a | F64_QNAN_BIT;
        if (f64_is_nan(b)) return b | F64_QNAN_BIT;
        return c | F64_QNAN_BIT;
    }
    if ((f64_is_inf(a) && f64_is_zero(b)) || (f64_is_zero(a) && f64_is_inf(b))) {
        env_raise(env, MICROS_FE_INVALID);
        return F64_QNAN;
    }
    if (f64_is_inf(a) || f64_is_inf(b)) {
        if (f64_is_inf(c) && psign != csign) {
            env_raise(env, MICROS_FE_INVALID);
            return F64_QNAN;
        }
        return (psign << 63) | F64_INF;
    }
    if (f64_is_inf(c)) {
        return c;
    }
    if (f64_is_zero(a) || f64_is_zero(b)) {
        if (f64_is_zero(c)) {
            if (psign == csign) return c;
            return env_round(env) == MICROS_FE_DOWNWARD ? F64_SIGN_MASK : 0ULL;
        }
        return c;
    }
    if (f64_is_zero(c)) {
        return micros_sfp_f64_mul(a, b, env);
    }

    uint64_t sa;
    uint64_t sb;
    uint64_t sc;
    int ea;
    int eb;
    int ec;
    uint64_t ma;
    uint64_t mb;
    uint64_t mc;

    f64_unpack(a, &sa, &ea, &ma);
    f64_unpack(b, &sb, &eb, &mb);
    f64_unpack(c, &sc, &ec, &mc);

    uint64_t p_hi;
    uint64_t p_lo;

    /* (ma << 11) * (mb << 11) has leading 1 at bit 126 or 127. */
    mul64_128(ma << 11, mb << 11, &p_hi, &p_lo);
    int pe = ea + eb - 1023;

    if ((p_hi & F64_SIGN_MASK) != 0) {
        rshift_sticky_u128(&p_hi, &p_lo, 2); /* align implicit 1 to bit 125 (hi bit 61) */
        ++pe;
    } else {
        rshift_sticky_u128(&p_hi, &p_lo, 1); /* align implicit 1 to bit 125 (hi bit 61) */
    }

    uint64_t c_hi = mc << 9; /* implicit 1 at bit 61 (bit 125 of 128-bit pair) */
    uint64_t c_lo = 0;

    if (pe < ec || (pe == ec && (p_hi < c_hi || (p_hi == c_hi && p_lo < c_lo)))) {
        uint64_t ts = psign; psign = csign; csign = ts;
        int te = pe; pe = ec; ec = te;
        uint64_t th = p_hi; p_hi = c_hi; c_hi = th;
        uint64_t tl = p_lo; p_lo = c_lo; c_lo = tl;
    }

    rshift_sticky_u128(&c_hi, &c_lo, pe - ec);

    uint64_t r_hi;
    uint64_t r_lo;

    if (psign == csign) {
        add128(p_hi, p_lo, c_hi, c_lo, &r_hi, &r_lo);
    } else {
        sub128(p_hi, p_lo, c_hi, c_lo, &r_hi, &r_lo);
        if (r_hi == 0 && r_lo == 0) {
            return env_round(env) == MICROS_FE_DOWNWARD ? F64_SIGN_MASK : 0ULL;
        }
    }

    /* Normalize (r_hi, r_lo) so leading 1 sits at bit 126 (r_hi bit 62). */
    int lz = r_hi != 0 ? clz64(r_hi) : (64 + clz64(r_lo));
    int shift = lz - 1;

    if (shift > 0) {
        lshift_u128(&r_hi, &r_lo, shift);
        pe -= (shift - 1);
    } else if (shift < 0) {
        rshift_sticky_u128(&r_hi, &r_lo, -shift);
        pe += (-shift + 1);
    } else {
        ++pe;
    }
    if (r_lo != 0) {
        r_hi |= 1ULL;
    }
    return f64_round_pack(env, psign, pe, r_hi);
}

int micros_sfp_f64_cmp(uint64_t a, uint64_t b, bool signal_on_qnan, struct micros_fenv_state *env)
{
    if (f64_is_nan(a) || f64_is_nan(b)) {
        if (signal_on_qnan || f64_is_snan(a) || f64_is_snan(b)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        return 2;
    }
    if (f64_is_zero(a) && f64_is_zero(b)) {
        return 0;
    }
    if (a == b) {
        return 0;
    }
    bool sa = (a & F64_SIGN_MASK) != 0;
    bool sb = (b & F64_SIGN_MASK) != 0;

    if (sa != sb) {
        return sa ? -1 : 1;
    }
    return sa ? (a > b ? -1 : 1) : (a < b ? -1 : 1);
}

bool micros_sfp_f64_unord(uint64_t a, uint64_t b, struct micros_fenv_state *env)
{
    if (f64_is_snan(a) || f64_is_snan(b)) {
        env_raise(env, MICROS_FE_INVALID);
    }
    return f64_is_nan(a) || f64_is_nan(b);
}

/* ---------- Binary64 <-> Integer conversions ---------- */

int64_t micros_sfp_f64_to_i64(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign;
    int exp;
    uint64_t mant;

    if (f64_is_nan(a)) {
        env_raise(env, MICROS_FE_INVALID);
        return INT64_MIN;
    }
    if (f64_is_zero(a)) {
        return 0;
    }
    f64_unpack(a, &sign, &exp, &mant);
    int unb = exp - 1023;

    if (unb < 0) {
        env_raise(env, MICROS_FE_INEXACT);
        return 0;
    }
    if (unb >= 63) {
        if (sign != 0 && unb == 63 && mant == F64_IMPLICIT) {
            return INT64_MIN;
        }
        env_raise(env, MICROS_FE_INVALID);
        return sign != 0 ? INT64_MIN : INT64_MAX;
    }
    uint64_t mag;

    if (unb >= 52) {
        mag = mant << (unb - 52);
    } else {
        int rshift = 52 - unb;

        if ((mant & ((1ULL << rshift) - 1ULL)) != 0) {
            env_raise(env, MICROS_FE_INEXACT);
        }
        mag = mant >> rshift;
    }
    return sign != 0 ? -(int64_t)mag : (int64_t)mag;
}

uint64_t micros_sfp_f64_to_u64(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign;
    int exp;
    uint64_t mant;

    if (f64_is_nan(a)) {
        env_raise(env, MICROS_FE_INVALID);
        return 0;
    }
    if (f64_is_zero(a)) {
        return 0;
    }
    f64_unpack(a, &sign, &exp, &mant);
    int unb = exp - 1023;

    if (sign != 0) {
        if (unb < 0) {
            env_raise(env, MICROS_FE_INEXACT);
            return 0;
        }
        env_raise(env, MICROS_FE_INVALID);
        return 0;
    }
    if (unb < 0) {
        env_raise(env, MICROS_FE_INEXACT);
        return 0;
    }
    if (unb >= 64) {
        env_raise(env, MICROS_FE_INVALID);
        return UINT64_MAX;
    }
    if (unb >= 52) {
        return mant << (unb - 52);
    }
    int rshift = 52 - unb;

    if ((mant & ((1ULL << rshift) - 1ULL)) != 0) {
        env_raise(env, MICROS_FE_INEXACT);
    }
    return mant >> rshift;
}

int32_t micros_sfp_f64_to_i32(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign;
    int exp;
    uint64_t mant;

    if (f64_is_nan(a)) {
        env_raise(env, MICROS_FE_INVALID);
        return INT32_MIN;
    }
    if (f64_is_zero(a)) {
        return 0;
    }
    f64_unpack(a, &sign, &exp, &mant);
    int unb = exp - 1023;

    if (unb < 0) {
        env_raise(env, MICROS_FE_INEXACT);
        return 0;
    }
    if (unb >= 31) {
        if (sign != 0 && unb == 31 && mant == F64_IMPLICIT) {
            return INT32_MIN;
        }
        if (sign != 0 && unb == 31) {
            /* Check if truncated integer part is exactly -2^31 (fractional bits discarded). */
            uint64_t int_part = mant >> (52 - 31);

            if (int_part == (UINT64_C(1) << 31)) {
                env_raise(env, MICROS_FE_INEXACT);
                return INT32_MIN;
            }
        }
        env_raise(env, MICROS_FE_INVALID);
        return sign != 0 ? INT32_MIN : INT32_MAX;
    }
    int rshift = 52 - unb;

    if ((mant & ((1ULL << rshift) - 1ULL)) != 0) {
        env_raise(env, MICROS_FE_INEXACT);
    }
    int32_t mag = (int32_t)(mant >> rshift);

    return sign != 0 ? -mag : mag;
}

uint32_t micros_sfp_f64_to_u32(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign;
    int exp;
    uint64_t mant;

    if (f64_is_nan(a)) {
        env_raise(env, MICROS_FE_INVALID);
        return 0;
    }
    if (f64_is_zero(a)) {
        return 0;
    }
    f64_unpack(a, &sign, &exp, &mant);
    int unb = exp - 1023;

    if (sign != 0) {
        if (unb < 0) {
            env_raise(env, MICROS_FE_INEXACT);
            return 0;
        }
        env_raise(env, MICROS_FE_INVALID);
        return 0;
    }
    if (unb < 0) {
        env_raise(env, MICROS_FE_INEXACT);
        return 0;
    }
    if (unb >= 32) {
        env_raise(env, MICROS_FE_INVALID);
        return UINT32_MAX;
    }
    int rshift = 52 - unb;

    if ((mant & ((1ULL << rshift) - 1ULL)) != 0) {
        env_raise(env, MICROS_FE_INEXACT);
    }
    return (uint32_t)(mant >> rshift);
}

uint64_t micros_sfp_u64_to_f64(uint64_t v, struct micros_fenv_state *env)
{
    if (v == 0) {
        return 0;
    }
    return f64_norm_round_pack(env, 0, 1023 + 62, v);
}

uint64_t micros_sfp_i64_to_f64(int64_t v, struct micros_fenv_state *env)
{
    if (v == 0) {
        return 0;
    }
    uint64_t sign = v < 0 ? 1ULL : 0ULL;
    uint64_t mag = v < 0 ? (uint64_t)(-(v + 1)) + 1ULL : (uint64_t)v;

    return f64_norm_round_pack(env, sign, 1023 + 62, mag);
}

uint64_t micros_sfp_i32_to_f64(int32_t v, struct micros_fenv_state *env)
{
    return micros_sfp_i64_to_f64((int64_t)v, env);
}

uint64_t micros_sfp_u32_to_f64(uint32_t v, struct micros_fenv_state *env)
{
    return micros_sfp_u64_to_f64((uint64_t)v, env);
}

/* ---------- Binary32 helpers ---------- */

static bool f32_is_nan(uint32_t a)
{
    return (a & F32_EXP_MASK) == F32_EXP_MASK && (a & F32_FRAC_MASK) != 0;
}

static bool f32_is_snan(uint32_t a)
{
    return f32_is_nan(a) && (a & F32_QNAN_BIT) == 0;
}

static bool f32_is_inf(uint32_t a)
{
    return (a & ~F32_SIGN_MASK) == F32_INF;
}

static bool f32_is_zero(uint32_t a)
{
    return (a & ~F32_SIGN_MASK) == 0;
}

static uint32_t f32_propagate_nan(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    if (f32_is_snan(a) || f32_is_snan(b)) {
        env_raise(env, MICROS_FE_INVALID);
    }
    if (f32_is_nan(a)) {
        return a | F32_QNAN_BIT;
    }
    return b | F32_QNAN_BIT;
}

static void f32_unpack(uint32_t a, uint32_t *sign, int *exp, uint32_t *mant)
{
    int raw_exp = (int)((a >> 23) & 0xffU);
    uint32_t frac = a & F32_FRAC_MASK;

    *sign = a >> 31;
    if (raw_exp == 0) {
        if (frac == 0) {
            *exp = 0;
            *mant = 0;
        } else {
            int shift = clz32(frac) - 8;

            *exp = 1 - shift;
            *mant = frac << shift;
        }
    } else {
        *exp = raw_exp;
        *mant = F32_IMPLICIT | frac;
    }
}

/*
 * Pack a binary32 result.
 * `sig` has implicit 1 at bit 30, 24 significant bits in bits 30..7,
 * and 7 rounding/sticky bits in bits 6..0.
 */
static uint32_t f32_round_pack(
    struct micros_fenv_state *env, uint32_t sign, int exp, uint32_t sig
)
{
    uint32_t rm = env_round(env);
    bool is_tiny = false;

    if (sig == 0) {
        return sign << 31;
    }
    if (exp <= 0) {
        is_tiny = true;
        sig = rshift_sticky_u32(sig, 1 - exp);
        exp = 0;
    }
    uint32_t round_bits = sig & 0x7fU;
    uint32_t mant = sig >> 7;
    bool inc = false;

    if (round_bits != 0) {
        env_raise(env, MICROS_FE_INEXACT);
        switch (rm) {
        case MICROS_FE_TONEAREST:
            inc = round_bits > 0x40U || (round_bits == 0x40U && (mant & 1U) != 0);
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
        if (exp == 0 && mant == F32_IMPLICIT) {
            exp = 1;
            is_tiny = false;
        } else if (mant == (F32_IMPLICIT << 1)) {
            mant >>= 1;
            ++exp;
        }
    }
    if (is_tiny && round_bits != 0) {
        env_raise(env, MICROS_FE_UNDERFLOW);
    }
    if (exp >= 0xff) {
        env_raise(env, MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        bool to_inf = (rm == MICROS_FE_TONEAREST)
            || (rm == MICROS_FE_UPWARD && sign == 0)
            || (rm == MICROS_FE_DOWNWARD && sign != 0);

        return (sign << 31) | (to_inf ? F32_INF : F32_MAX_MAG);
    }
    if (exp == 0) {
        return (sign << 31) | (mant & F32_FRAC_MASK);
    }
    return (sign << 31) | ((uint32_t)exp << 23) | (mant & F32_FRAC_MASK);
}

uint32_t micros_sfp_f32_round_pack(
    uint32_t sign, int exp, uint32_t sig, struct micros_fenv_state *env
)
{
    return f32_round_pack(env, sign, exp, sig);
}

static uint32_t f32_norm_round_pack(
    struct micros_fenv_state *env, uint32_t sign, int exp, uint32_t sig
)
{
    if (sig == 0) {
        return sign << 31;
    }
    int lz = clz32(sig);
    int shift = lz - 1;

    if (shift > 0) {
        sig <<= shift;
        exp -= shift;
    } else if (shift < 0) {
        sig = rshift_sticky_u32(sig, -shift);
        exp += -shift;
    }
    return f32_round_pack(env, sign, exp, sig);
}

uint32_t micros_sfp_f32_add(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    uint32_t sa = a >> 31;
    uint32_t sb = b >> 31;

    if (f32_is_nan(a) || f32_is_nan(b)) {
        return f32_propagate_nan(a, b, env);
    }
    if (f32_is_inf(a) || f32_is_inf(b)) {
        if (f32_is_inf(a) && f32_is_inf(b) && sa != sb) {
            env_raise(env, MICROS_FE_INVALID);
            return F32_QNAN;
        }
        return f32_is_inf(a) ? a : b;
    }
    if (f32_is_zero(a) && f32_is_zero(b)) {
        if (sa == sb) {
            return a;
        }
        return env_round(env) == MICROS_FE_DOWNWARD ? F32_SIGN_MASK : 0U;
    }
    if (f32_is_zero(a)) return b;
    if (f32_is_zero(b)) return a;

    int ea;
    int eb;
    uint32_t ma;
    uint32_t mb;

    f32_unpack(a, &sa, &ea, &ma);
    f32_unpack(b, &sb, &eb, &mb);

    uint32_t siga = ma << 7;
    uint32_t sigb = mb << 7;

    if (ea < eb || (ea == eb && siga < sigb)) {
        uint32_t ts = sa; sa = sb; sb = ts;
        int te = ea; ea = eb; eb = te;
        uint32_t tm = siga; siga = sigb; sigb = tm;
    }
    sigb = rshift_sticky_u32(sigb, ea - eb);
    if (sa == sb) {
        uint32_t sum = siga + sigb;

        if ((sum & F32_SIGN_MASK) != 0) {
            sum = rshift_sticky_u32(sum, 1);
            ++ea;
        }
        return f32_round_pack(env, sa, ea, sum);
    }
    uint32_t res = siga - sigb;

    if (res == 0) {
        return env_round(env) == MICROS_FE_DOWNWARD ? F32_SIGN_MASK : 0U;
    }
    return f32_norm_round_pack(env, sa, ea, res);
}

uint32_t micros_sfp_f32_sub(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    if (f32_is_nan(a) || f32_is_nan(b)) {
        return f32_propagate_nan(a, b, env);
    }
    return micros_sfp_f32_add(a, b ^ F32_SIGN_MASK, env);
}

uint32_t micros_sfp_f32_mul(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    uint32_t sign = (a ^ b) >> 31;

    if (f32_is_nan(a) || f32_is_nan(b)) {
        return f32_propagate_nan(a, b, env);
    }
    if (f32_is_inf(a) || f32_is_inf(b)) {
        if (f32_is_zero(a) || f32_is_zero(b)) {
            env_raise(env, MICROS_FE_INVALID);
            return F32_QNAN;
        }
        return (sign << 31) | F32_INF;
    }
    if (f32_is_zero(a) || f32_is_zero(b)) {
        return sign << 31;
    }

    uint32_t sa;
    uint32_t sb;
    int ea;
    int eb;
    uint32_t ma;
    uint32_t mb;

    f32_unpack(a, &sa, &ea, &ma);
    f32_unpack(b, &sb, &eb, &mb);

    uint64_t prod = (uint64_t)ma * (uint64_t)mb; /* 47 or 48 bits */
    int exp = ea + eb - 127;
    uint32_t sig;

    if ((prod & (UINT64_C(1) << 47)) != 0) {
        sig = (uint32_t)rshift_sticky_u64(prod, 17);
        ++exp;
    } else {
        sig = (uint32_t)rshift_sticky_u64(prod, 16);
    }
    return f32_round_pack(env, sign, exp, sig);
}

uint32_t micros_sfp_f32_div(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    uint32_t sign = (a ^ b) >> 31;

    if (f32_is_nan(a) || f32_is_nan(b)) {
        return f32_propagate_nan(a, b, env);
    }
    if (f32_is_inf(a)) {
        if (f32_is_inf(b)) {
            env_raise(env, MICROS_FE_INVALID);
            return F32_QNAN;
        }
        return (sign << 31) | F32_INF;
    }
    if (f32_is_inf(b)) {
        return sign << 31;
    }
    if (f32_is_zero(b)) {
        if (f32_is_zero(a)) {
            env_raise(env, MICROS_FE_INVALID);
            return F32_QNAN;
        }
        env_raise(env, MICROS_FE_DIVBYZERO);
        return (sign << 31) | F32_INF;
    }
    if (f32_is_zero(a)) {
        return sign << 31;
    }

    uint32_t sa;
    uint32_t sb;
    int ea;
    int eb;
    uint32_t ma;
    uint32_t mb;

    f32_unpack(a, &sa, &ea, &ma);
    f32_unpack(b, &sb, &eb, &mb);

    int exp = ea - eb + 127;

    if (ma < mb) {
        ma <<= 1;
        --exp;
    }
    uint64_t num = (uint64_t)ma << 30;
    uint64_t q = num / (uint64_t)mb;
    uint64_t rem = num % (uint64_t)mb;
    uint32_t sig = (uint32_t)q | (rem != 0 ? 1U : 0U);

    return f32_round_pack(env, sign, exp, sig);
}

uint32_t micros_sfp_f32_sqrt(uint32_t a, struct micros_fenv_state *env)
{
    uint32_t sign = a >> 31;

    if (f32_is_nan(a)) {
        return f32_propagate_nan(a, a, env);
    }
    if (f32_is_zero(a)) {
        return a;
    }
    if (sign != 0) {
        env_raise(env, MICROS_FE_INVALID);
        return F32_QNAN;
    }
    if (f32_is_inf(a)) {
        return a;
    }

    int ea;
    uint32_t ma;

    f32_unpack(a, &sign, &ea, &ma);
    int unb = ea - 127;

    if ((unb & 1) != 0) {
        ma <<= 1;
        --unb;
    }
    int exp = (unb / 2) + 127;
    uint64_t rad = (uint64_t)ma << 27; /* bit 50 (or 51) is MSB -> 26 iterations */
    uint64_t rem = 0;
    uint64_t root = 0;

    for (int i = 0; i < 26; ++i) {
        uint64_t top2 = (rad >> 50) & 3ULL;

        rad <<= 2;
        rem = (rem << 2) | top2;
        uint64_t trial = (root << 2) | 1ULL;

        root <<= 1;
        if (rem >= trial) {
            rem -= trial;
            root |= 1ULL;
        }
    }
    uint32_t sig = (uint32_t)(root << 5) | (rem != 0 ? 1U : 0U);

    return f32_round_pack(env, 0, exp, sig);
}

uint32_t micros_sfp_f32_fma(uint32_t a, uint32_t b, uint32_t c, struct micros_fenv_state *env)
{
    uint32_t psign = (a ^ b) >> 31;
    uint32_t csign = c >> 31;

    if (f32_is_nan(a) || f32_is_nan(b) || f32_is_nan(c)) {
        if (f32_is_snan(a) || f32_is_snan(b) || f32_is_snan(c)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        if ((f32_is_inf(a) && f32_is_zero(b)) || (f32_is_zero(a) && f32_is_inf(b))) {
            env_raise(env, MICROS_FE_INVALID);
        }
        if (f32_is_nan(a)) return a | F32_QNAN_BIT;
        if (f32_is_nan(b)) return b | F32_QNAN_BIT;
        return c | F32_QNAN_BIT;
    }
    if ((f32_is_inf(a) && f32_is_zero(b)) || (f32_is_zero(a) && f32_is_inf(b))) {
        env_raise(env, MICROS_FE_INVALID);
        return F32_QNAN;
    }
    if (f32_is_inf(a) || f32_is_inf(b)) {
        if (f32_is_inf(c) && psign != csign) {
            env_raise(env, MICROS_FE_INVALID);
            return F32_QNAN;
        }
        return (psign << 31) | F32_INF;
    }
    if (f32_is_inf(c)) {
        return c;
    }
    if (f32_is_zero(a) || f32_is_zero(b)) {
        if (f32_is_zero(c)) {
            if (psign == csign) return c;
            return env_round(env) == MICROS_FE_DOWNWARD ? F32_SIGN_MASK : 0U;
        }
        return c;
    }
    if (f32_is_zero(c)) {
        return micros_sfp_f32_mul(a, b, env);
    }

    uint32_t sa;
    uint32_t sb;
    uint32_t sc;
    int ea;
    int eb;
    int ec;
    uint32_t ma;
    uint32_t mb;
    uint32_t mc;

    f32_unpack(a, &sa, &ea, &ma);
    f32_unpack(b, &sb, &eb, &mb);
    f32_unpack(c, &sc, &ec, &mc);

    uint64_t prod = (uint64_t)ma * (uint64_t)mb;
    int pexp = ea + eb - 127;

    if (prod >= (UINT64_C(1) << 47)) {
        prod <<= 15;
        ++pexp;
    } else {
        prod <<= 16;
    }
    uint64_t csig = (uint64_t)mc << 39;
    uint32_t big_sign = psign;
    int big_exp = pexp;
    uint64_t big = prod;
    uint32_t small_sign = csign;
    int small_exp = ec;
    uint64_t small = csig;

    if (big_exp < small_exp || (big_exp == small_exp && big < small)) {
        big_sign = csign;
        big_exp = ec;
        big = csig;
        small_sign = psign;
        small_exp = pexp;
        small = prod;
    }

    int diff = big_exp - small_exp;
    uint64_t s_hi = 0;
    bool lost = false;

    if (diff == 0) {
        s_hi = small;
    } else if (diff >= 64) {
        s_hi = 0;
        lost = (small != 0);
    } else {
        s_hi = small >> diff;
        lost = (small & ((UINT64_C(1) << diff) - 1ULL)) != 0;
    }

    uint64_t res;

    if (big_sign == small_sign) {
        res = big + s_hi;
        if (res >= (UINT64_C(1) << 63)) {
            if ((res & 1ULL) != 0) {
                lost = true;
            }
            res >>= 1;
            ++big_exp;
        }
    } else {
        res = big - s_hi - (lost ? 1ULL : 0ULL);
        if (res == 0 && !lost) {
            return env_round(env) == MICROS_FE_DOWNWARD ? F32_SIGN_MASK : 0U;
        }
        int lz = clz64(res);
        int lsh = lz - 1;

        if (lsh > 0) {
            res <<= lsh;
            big_exp -= lsh;
        }
    }

    uint32_t sig32 = (uint32_t)(res >> 32)
        | (((res & UINT64_C(0xffffffff)) != 0 || lost) ? 1U : 0U);

    return f32_round_pack(env, big_sign, big_exp, sig32);
}

int micros_sfp_f32_cmp(uint32_t a, uint32_t b, bool signal_on_qnan, struct micros_fenv_state *env)
{
    if (f32_is_nan(a) || f32_is_nan(b)) {
        if (signal_on_qnan || f32_is_snan(a) || f32_is_snan(b)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        return 2;
    }
    if (f32_is_zero(a) && f32_is_zero(b)) return 0;
    if (a == b) return 0;
    bool sa = (a & F32_SIGN_MASK) != 0;
    bool sb = (b & F32_SIGN_MASK) != 0;

    if (sa != sb) return sa ? -1 : 1;
    return sa ? (a > b ? -1 : 1) : (a < b ? -1 : 1);
}

bool micros_sfp_f32_unord(uint32_t a, uint32_t b, struct micros_fenv_state *env)
{
    if (f32_is_snan(a) || f32_is_snan(b)) {
        env_raise(env, MICROS_FE_INVALID);
    }
    return f32_is_nan(a) || f32_is_nan(b);
}

int64_t micros_sfp_f32_to_i64(uint32_t a, struct micros_fenv_state *env)
{
    return micros_sfp_f64_to_i64(micros_sfp_f32_to_f64(a, env), env);
}

uint64_t micros_sfp_f32_to_u64(uint32_t a, struct micros_fenv_state *env)
{
    return micros_sfp_f64_to_u64(micros_sfp_f32_to_f64(a, env), env);
}

int32_t micros_sfp_f32_to_i32(uint32_t a, struct micros_fenv_state *env)
{
    return micros_sfp_f64_to_i32(micros_sfp_f32_to_f64(a, env), env);
}

uint32_t micros_sfp_f32_to_u32(uint32_t a, struct micros_fenv_state *env)
{
    return micros_sfp_f64_to_u32(micros_sfp_f32_to_f64(a, env), env);
}

uint32_t micros_sfp_u64_to_f32(uint64_t v, struct micros_fenv_state *env)
{
    if (v == 0) return 0;
    int lz = clz64(v);
    int exp = 127 + (63 - lz);
    uint64_t aligned = v << lz; /* bit 63 = implicit 1 */
    uint32_t sig = (uint32_t)rshift_sticky_u64(aligned, 33); /* bit 30 = implicit 1 */

    return f32_round_pack(env, 0, exp, sig);
}

uint32_t micros_sfp_i64_to_f32(int64_t v, struct micros_fenv_state *env)
{
    if (v == 0) return 0;
    uint32_t sign = v < 0 ? 1U : 0U;
    uint64_t mag = v < 0 ? (uint64_t)(-(v + 1)) + 1ULL : (uint64_t)v;
    int lz = clz64(mag);
    int exp = 127 + (63 - lz);
    uint64_t aligned = mag << lz;
    uint32_t sig = (uint32_t)rshift_sticky_u64(aligned, 33);

    return f32_round_pack(env, sign, exp, sig);
}

uint32_t micros_sfp_i32_to_f32(int32_t v, struct micros_fenv_state *env)
{
    return micros_sfp_i64_to_f32((int64_t)v, env);
}

uint32_t micros_sfp_u32_to_f32(uint32_t v, struct micros_fenv_state *env)
{
    return micros_sfp_u64_to_f32((uint64_t)v, env);
}

uint64_t micros_sfp_f32_to_f64(uint32_t a, struct micros_fenv_state *env)
{
    uint32_t sign;
    int exp;
    uint32_t mant;

    if (f32_is_nan(a)) {
        if (f32_is_snan(a)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        return ((uint64_t)(a >> 31) << 63) | F64_QNAN | ((uint64_t)(a & F32_FRAC_MASK) << 29);
    }
    if (f32_is_inf(a)) {
        return ((uint64_t)(a >> 31) << 63) | F64_INF;
    }
    if (f32_is_zero(a)) {
        return (uint64_t)(a >> 31) << 63;
    }
    f32_unpack(a, &sign, &exp, &mant);
    return ((uint64_t)sign << 63)
        | ((uint64_t)(exp - 127 + 1023) << 52)
        | (((uint64_t)mant & F32_FRAC_MASK) << 29);
}

uint32_t micros_sfp_f64_to_f32(uint64_t a, struct micros_fenv_state *env)
{
    uint64_t sign;
    int exp;
    uint64_t mant;

    if (f64_is_nan(a)) {
        if (f64_is_snan(a)) {
            env_raise(env, MICROS_FE_INVALID);
        }
        return ((uint32_t)(a >> 63) << 31) | F32_QNAN | (uint32_t)((a & F64_FRAC_MASK) >> 29);
    }
    if (f64_is_inf(a)) {
        return ((uint32_t)(a >> 63) << 31) | F32_INF;
    }
    if (f64_is_zero(a)) {
        return (uint32_t)(a >> 63) << 31;
    }
    f64_unpack(a, &sign, &exp, &mant);
    int exp32 = exp - 1023 + 127;
    uint32_t sig = (uint32_t)rshift_sticky_u64(mant, 22); /* bit 52 -> bit 30 */

    return f32_round_pack(env, (uint32_t)sign, exp32, sig);
}
