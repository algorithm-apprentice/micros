#define _GNU_SOURCE
#include "lib/posix/posix_fpfmt_core.h"
#include "lib/posix/posix_math_host.h"
#include "lib/posix/posix_softfp_core.h"

#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FENV_ACCESS ON

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static uint64_t d2u(double x) { uint64_t u; memcpy(&u, &x, 8); return u; }
static double u2d(uint64_t u) { double x; memcpy(&x, &u, 8); return x; }
static uint32_t f2u(float x) { uint32_t u; memcpy(&u, &x, 4); return u; }
static float u2f(uint32_t u) { float x; memcpy(&x, &u, 4); return x; }

static uint32_t host_fe_to_sfp(int hx)
{
    uint32_t out = 0;

    if ((hx & FE_INVALID) != 0) out |= MICROS_FE_INVALID;
    if ((hx & FE_DIVBYZERO) != 0) out |= MICROS_FE_DIVBYZERO;
    if ((hx & FE_OVERFLOW) != 0) out |= MICROS_FE_OVERFLOW;
    if ((hx & FE_UNDERFLOW) != 0) out |= MICROS_FE_UNDERFLOW;
    if ((hx & FE_INEXACT) != 0) out |= MICROS_FE_INEXACT;
    return out;
}

static bool fe_excepts_match(uint32_t got_ex, uint32_t host_ex, uint64_t got_bits)
{
    if (got_ex == host_ex) {
        return true;
    }
    /* IEEE-754 allows after-rounding tininess (RISC-V) vs before-rounding (x86_64)
     * strictly when an inexact subnormal rounds up to +-DBL_MIN (0x0010000000000000). */
    return (got_bits & UINT64_C(0x7fffffffffffffff)) == UINT64_C(0x0010000000000000)
        && host_ex == (got_ex | MICROS_FE_UNDERFLOW)
        && (got_ex & MICROS_FE_INEXACT) != 0;
}

static bool f64_bits_match(uint64_t got, uint64_t ref)
{
    bool gn = (got & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000);
    bool rn = (ref & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000);

    if (gn && rn) return true;
    return got == ref;
}

static bool f32_bits_match(uint32_t got, uint32_t ref)
{
    bool gn = (got & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000);
    bool rn = (ref & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000);

    if (gn && rn) return true;
    return got == ref;
}

static uint64_t ulp_diff_f64(double a, double b)
{
    if (isnan(a) && isnan(b)) return 0;
    if (isnan(a) || isnan(b)) return UINT64_MAX;
    if (isinf(a) && isinf(b) && (signbit(a) == signbit(b))) return 0;
    if (isinf(a) || isinf(b)) return UINT64_MAX;
    uint64_t ua = d2u(a);
    uint64_t ub = d2u(b);
    int64_t sa = (ua & UINT64_C(0x8000000000000000)) ? -(int64_t)(ua & UINT64_C(0x7fffffffffffffff)) : (int64_t)ua;
    int64_t sb = (ub & UINT64_C(0x8000000000000000)) ? -(int64_t)(ub & UINT64_C(0x7fffffffffffffff)) : (int64_t)ub;
    uint64_t diff = sa >= sb ? (uint64_t)(sa - sb) : (uint64_t)(sb - sa);

    return diff;
}

static int test_softfp_differential(void)
{
    static const uint64_t vals64[] = {
        UINT64_C(0x0000000000000000), /* +0.0 */
        UINT64_C(0x8000000000000000), /* -0.0 */
        UINT64_C(0x0000000000000001), /* smallest subnormal */
        UINT64_C(0x8000000000000001), /* -smallest subnormal */
        UINT64_C(0x000fffffffffffff), /* largest subnormal */
        UINT64_C(0x0010000000000000), /* smallest normal */
        UINT64_C(0x3ff0000000000000), /* 1.0 */
        UINT64_C(0xbff0000000000000), /* -1.0 */
        UINT64_C(0x3ff0000000000001), /* 1.0 + eps */
        UINT64_C(0x400921fb54442d18), /* pi */
        UINT64_C(0xc005bf0a8b145769), /* -e */
        UINT64_C(0x4330000000000000), /* 2^52 */
        UINT64_C(0x7fefffffffffffff), /* DBL_MAX */
        UINT64_C(0xffefffffffffffff), /* -DBL_MAX */
        UINT64_C(0x7ff0000000000000), /* +Inf */
        UINT64_C(0xfff0000000000000), /* -Inf */
        UINT64_C(0x7ff8000000000000), /* qNaN */
    };
    static const struct { int host_rm; uint32_t sfp_rm; } modes[4] = {
        {FE_TONEAREST, MICROS_FE_TONEAREST},
        {FE_TOWARDZERO, MICROS_FE_TOWARDZERO},
        {FE_DOWNWARD, MICROS_FE_DOWNWARD},
        {FE_UPWARD, MICROS_FE_UPWARD},
    };
    const size_t N64 = sizeof(vals64) / sizeof(vals64[0]);

    for (size_t m = 0; m < 4; ++m) {
        EXPECT_TRUE(fesetround(modes[m].host_rm) == 0);
        struct micros_fenv_state env = {.round = modes[m].sfp_rm, .excepts = 0};

        for (size_t i = 0; i < N64; ++i) {
            volatile double a = u2d(vals64[i]);
            volatile double sq_ref = sqrt((double)a);
            uint64_t sq_got = micros_sfp_f64_sqrt(vals64[i], &env);

            EXPECT_TRUE(f64_bits_match(sq_got, d2u((double)sq_ref)));

            volatile float f_ref = (float)a;
            uint32_t f_got = micros_sfp_f64_to_f32(vals64[i], &env);

            EXPECT_TRUE(f32_bits_match(f_got, f2u((float)f_ref)));

            for (size_t j = 0; j < N64; ++j) {
                volatile double b = u2d(vals64[j]);
                uint32_t hx;

                feclearexcept(FE_ALL_EXCEPT);
                volatile double add_r = a + b;
                hx = host_fe_to_sfp(fetestexcept(FE_ALL_EXCEPT));
                env.excepts = 0;
                uint64_t add_g = micros_sfp_f64_add(vals64[i], vals64[j], &env);
                EXPECT_TRUE(f64_bits_match(add_g, d2u((double)add_r)));
                EXPECT_TRUE(fe_excepts_match(env.excepts, hx, add_g));

                feclearexcept(FE_ALL_EXCEPT);
                volatile double sub_r = a - b;
                hx = host_fe_to_sfp(fetestexcept(FE_ALL_EXCEPT));
                env.excepts = 0;
                uint64_t sub_g = micros_sfp_f64_sub(vals64[i], vals64[j], &env);
                EXPECT_TRUE(f64_bits_match(sub_g, d2u((double)sub_r)));
                EXPECT_TRUE(fe_excepts_match(env.excepts, hx, sub_g));

                feclearexcept(FE_ALL_EXCEPT);
                volatile double mul_r = a * b;
                hx = host_fe_to_sfp(fetestexcept(FE_ALL_EXCEPT));
                env.excepts = 0;
                uint64_t mul_g = micros_sfp_f64_mul(vals64[i], vals64[j], &env);
                EXPECT_TRUE(f64_bits_match(mul_g, d2u((double)mul_r)));
                EXPECT_TRUE(fe_excepts_match(env.excepts, hx, mul_g));

                feclearexcept(FE_ALL_EXCEPT);
                volatile double div_r = a / b;
                hx = host_fe_to_sfp(fetestexcept(FE_ALL_EXCEPT));
                env.excepts = 0;
                uint64_t div_g = micros_sfp_f64_div(vals64[i], vals64[j], &env);
                EXPECT_TRUE(f64_bits_match(div_g, d2u((double)div_r)));
                EXPECT_TRUE(fe_excepts_match(env.excepts, hx, div_g));
            }
        }
    }
    EXPECT_TRUE(fesetround(FE_TONEAREST) == 0);

    /* Exact FMA tests (f64 cancellation + f32 single-rounding against double-rounding counterexample) */
    struct micros_fenv_state env = {.round = MICROS_FE_TONEAREST, .excepts = 0};
    double fa = 1.0 + ldexp(1.0, -52);
    double fb = 1.0 + ldexp(1.0, -52);
    double fc = -1.0 - ldexp(1.0, -51);
    uint64_t fma_got = micros_sfp_f64_fma(d2u(fa), d2u(fb), d2u(fc), &env);

    EXPECT_TRUE(f64_bits_match(fma_got, d2u(fma(fa, fb, fc))));

    for (size_t m = 0; m < 4; ++m) {
        EXPECT_TRUE(fesetround(modes[m].host_rm) == 0);
        env.round = modes[m].sfp_rm;
        env.excepts = 0;
        uint32_t f32a = 0x39800001U;
        uint32_t f32b = 0x397ffffeU;
        uint32_t f32c = 0x3f800001U;
        uint32_t got_f32 = micros_sfp_f32_fma(f32a, f32b, f32c, &env);
        float ref_f32 = fmaf(u2f(f32a), u2f(f32b), u2f(f32c));

        EXPECT_TRUE(f32_bits_match(got_f32, f2u(ref_f32)));
        if (modes[m].sfp_rm == MICROS_FE_TONEAREST) {
            EXPECT_TRUE(got_f32 == 0x3f800001U);
        }
        /* Subtraction cancellation & subnormal FMA */
        uint32_t sub_got = micros_sfp_f32_fma(0x3f800001U, 0x3f800001U, 0xbf800002U, &env);
        float sub_ref = fmaf(u2f(0x3f800001U), u2f(0x3f800001U), u2f(0xbf800002U));

        EXPECT_TRUE(f32_bits_match(sub_got, f2u(sub_ref)));
    }
    EXPECT_TRUE(fesetround(FE_TONEAREST) == 0);

    /* f32 differential checks across all 4 rounding modes */
    static const uint32_t vals32[] = {
        0x00000000U, 0x80000000U, 0x00000001U, 0x007fffffU, 0x00800000U,
        0x3f800000U, 0xbf800000U, 0x40490fdbU, 0x7f7fffffU, 0x7f800000U, 0xff800000U, 0x7fc00000U,
    };
    const size_t N32 = sizeof(vals32) / sizeof(vals32[0]);

    for (size_t m = 0; m < 4; ++m) {
        EXPECT_TRUE(fesetround(modes[m].host_rm) == 0);
        env.round = modes[m].sfp_rm;
        for (size_t i = 0; i < N32; ++i) {
            volatile float a = u2f(vals32[i]);
            volatile float sq_r = sqrtf((float)a);

            EXPECT_TRUE(f32_bits_match(micros_sfp_f32_sqrt(vals32[i], &env), f2u((float)sq_r)));
            for (size_t j = 0; j < N32; ++j) {
                volatile float b = u2f(vals32[j]);
                volatile float add_r = a + b;
                volatile float sub_r = a - b;
                volatile float mul_r = a * b;
                volatile float div_r = a / b;

                EXPECT_TRUE(f32_bits_match(micros_sfp_f32_add(vals32[i], vals32[j], &env), f2u((float)add_r)));
                EXPECT_TRUE(f32_bits_match(micros_sfp_f32_sub(vals32[i], vals32[j], &env), f2u((float)sub_r)));
                EXPECT_TRUE(f32_bits_match(micros_sfp_f32_mul(vals32[i], vals32[j], &env), f2u((float)mul_r)));
                EXPECT_TRUE(f32_bits_match(micros_sfp_f32_div(vals32[i], vals32[j], &env), f2u((float)div_r)));
            }
        }
    }
    EXPECT_TRUE(fesetround(FE_TONEAREST) == 0);

    /* Integer conversions & exception flags */
    env.round = MICROS_FE_TONEAREST;
    env.excepts = 0;
    EXPECT_TRUE(micros_sfp_f64_to_i64(d2u(-42.9), &env) == -42 && (env.excepts & MICROS_FE_INEXACT) != 0);
    env.excepts = 0;
    EXPECT_TRUE(micros_sfp_f64_to_u64(d2u(18446744073709549568.0), &env) == UINT64_C(18446744073709549568));
    EXPECT_TRUE(f64_bits_match(micros_sfp_i64_to_f64(INT64_MIN, &env), d2u((double)INT64_MIN)));
    EXPECT_TRUE(f64_bits_match(micros_sfp_u64_to_f64(UINT64_MAX, &env), d2u((double)UINT64_MAX)));
    env.excepts = 0;
    (void)micros_sfp_f64_div(d2u(1.0), d2u(0.0), &env);
    EXPECT_TRUE((env.excepts & MICROS_FE_DIVBYZERO) != 0);
    env.excepts = 0;
    (void)micros_sfp_f64_div(d2u(0.0), d2u(0.0), &env);
    EXPECT_TRUE((env.excepts & MICROS_FE_INVALID) != 0);
    return 0;
}

static int test_math_differential(void)
{
    static const double xs[] = {
        -100.0, -10.5, -3.141592653589793, -1.5, -1.0, -0.75, -0.25, -1e-7, -0.0,
        0.0, 1e-7, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.141592653589793, 10.5, 50.0, 100.0,
    };

    for (size_t i = 0; i < sizeof(xs) / sizeof(xs[0]); ++i) {
        double x = xs[i];

        EXPECT_TRUE(ulp_diff_f64(micros_m_sin(x), sin(x)) <= 4);
        EXPECT_TRUE(ulp_diff_f64(micros_m_cos(x), cos(x)) <= 4);
        EXPECT_TRUE(ulp_diff_f64(micros_m_tan(x), tan(x)) <= 8);
        EXPECT_TRUE(ulp_diff_f64(micros_m_atan(x), atan(x)) <= 4);
        EXPECT_TRUE(ulp_diff_f64(micros_m_cbrt(x), cbrt(x)) <= 4);
        EXPECT_TRUE(ulp_diff_f64(micros_m_erf(x), erf(x)) <= 16);
        EXPECT_TRUE(ulp_diff_f64(micros_m_erfc(x), erfc(x)) <= 64);
        EXPECT_TRUE(ulp_diff_f64(micros_m_tanh(x), tanh(x)) <= 4);
        EXPECT_TRUE(ulp_diff_f64(micros_m_asinh(x), asinh(x)) <= 4);
        if (fabs(x) <= 50.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_exp(x), exp(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_exp2(x), exp2(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_expm1(x), expm1(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_sinh(x), sinh(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_cosh(x), cosh(x)) <= 4);
        }
        if (x > 0.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_log(x), log(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_log2(x), log2(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_log10(x), log10(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_sqrt(x), sqrt(x)) == 0);
        }
        if (x > -1.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_log1p(x), log1p(x)) <= 4);
        }
        if (fabs(x) <= 1.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_asin(x), asin(x)) <= 4);
            EXPECT_TRUE(ulp_diff_f64(micros_m_acos(x), acos(x)) <= 4);
        }
        if (fabs(x) < 1.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_atanh(x), atanh(x)) <= 4);
        }
        if (x >= 1.0) {
            EXPECT_TRUE(ulp_diff_f64(micros_m_acosh(x), acosh(x)) <= 4);
        }
        EXPECT_TRUE(micros_m_floor(x) == floor(x));
        EXPECT_TRUE(micros_m_ceil(x) == ceil(x));
        EXPECT_TRUE(micros_m_trunc(x) == trunc(x));
        EXPECT_TRUE(micros_m_round(x) == round(x));
        EXPECT_TRUE(micros_m_rint(x) == rint(x));
    }

    /* Special functions: pow, hypot, atan2, fmod, remquo, lgamma, tgamma */
    EXPECT_TRUE(ulp_diff_f64(micros_m_pow(2.5, 3.5), pow(2.5, 3.5)) <= 8);
    EXPECT_TRUE(micros_m_pow(2.0, 10.0) == 1024.0);
    EXPECT_TRUE(micros_m_pow(-2.0, 3.0) == -8.0);
    EXPECT_TRUE(micros_m_pow(1.0, (double)NAN) == 1.0);
    EXPECT_TRUE(micros_m_pow((double)NAN, 0.0) == 1.0);
    EXPECT_TRUE(ulp_diff_f64(micros_m_hypot(3.0, 4.0), 5.0) == 0);
    EXPECT_TRUE(isinf(micros_m_hypot((double)INFINITY, (double)NAN)));
    EXPECT_TRUE(ulp_diff_f64(micros_m_atan2(1.0, -1.0), atan2(1.0, -1.0)) <= 4);
    EXPECT_TRUE(ulp_diff_f64(micros_m_fmod(5.3, 2.0), fmod(5.3, 2.0)) == 0);
    {
        int q1 = 0, q2 = 0;

        EXPECT_TRUE(ulp_diff_f64(micros_m_remquo(10.3, 3.0, &q1), remquo(10.3, 3.0, &q2)) == 0);
        EXPECT_TRUE((q1 & 7) == (q2 & 7));
    }
    static const double gxs[] = {0.5, 1.0, 2.0, 3.5, 5.0, 10.0, -0.5, -1.5, -2.5};

    for (size_t i = 0; i < sizeof(gxs) / sizeof(gxs[0]); ++i) {
        double x = gxs[i];
        double ref_lg = lgamma(x);
        int ref_sg = signgam;
        double got_lg = micros_m_lgamma(x);
        double ref_tg = tgamma(x);
        double got_tg = micros_m_tgamma(x);

        EXPECT_TRUE(fabs(got_lg - ref_lg) <= 1e-12 * (1.0 + fabs(ref_lg)));
        EXPECT_TRUE(micros_m_signgam == ref_sg);
        EXPECT_TRUE(fabs(got_tg - ref_tg) <= 1e-11 * (1.0 + fabs(ref_tg)));
    }

    /* Regression tests for numerical accuracy, single rounding, and errno */
    /* scalbn single-rounding against double-rounding counterexample */
    EXPECT_TRUE(d2u(micros_m_scalbn(u2d(UINT64_C(0x3fe7ffffffffffff)), -1073)) == UINT64_C(1));

    /* fmaf single-rounding counterexample */
    EXPECT_TRUE(f2u(micros_m_fmaf(u2f(0x39800001U), u2f(0x397ffffeU), u2f(0x3f800001U))) == 0x3f800001U);

    /* tgamma / lgamma near negative integers and deep negative subnormal/underflow */
    EXPECT_TRUE(fabs(micros_m_tgamma(-1e-20) - tgamma(-1e-20)) <= 1e-12 * fabs(tgamma(-1e-20)));
    EXPECT_TRUE(fabs(micros_m_lgamma(-1e-20) - lgamma(-1e-20)) <= 1e-12 * fabs(lgamma(-1e-20)));
    EXPECT_TRUE(micros_m_signgam == -1);
    EXPECT_TRUE(fabs(micros_m_tgamma(-171.5) - tgamma(-171.5)) <= 1e-11 * fabs(tgamma(-171.5)));
    errno = 0;
    EXPECT_TRUE(micros_m_tgamma(-200.5) == 0.0 && signbit(micros_m_tgamma(-200.5)) && errno == ERANGE);

    /* sinh/cosh/asinh/acosh high-magnitude precision (full 53-bit M_LN2) */
    EXPECT_TRUE(ulp_diff_f64(micros_m_sinh(710.0), sinh(710.0)) <= 4);
    EXPECT_TRUE(ulp_diff_f64(micros_m_cosh(710.0), cosh(710.0)) <= 4);
    EXPECT_TRUE(ulp_diff_f64(micros_m_asinh(1e9), asinh(1e9)) <= 4);
    EXPECT_TRUE(ulp_diff_f64(micros_m_acosh(1e9), acosh(1e9)) <= 4);

    /* remquo subnormal y without half_y underflow */
    {
        int q_sub = 0;
        double r_sub = micros_m_remquo(u2d(UINT64_C(2)), u2d(UINT64_C(3)), &q_sub);

        EXPECT_TRUE(d2u(r_sub) == (UINT64_C(0x8000000000000000) | UINT64_C(1)));
        EXPECT_TRUE((q_sub & 7) == 1);
    }

    /* pow extreme negative integer exponent & y*log(x) overflow/underflow */
    EXPECT_TRUE(fabs(micros_m_pow(1e155, -2.0) - pow(1e155, -2.0)) <= 1e-12 * pow(1e155, -2.0));
    errno = 0;
    EXPECT_TRUE(isinf(micros_m_pow(1e-200, -2.0)) && errno == ERANGE);
    errno = 0;
    EXPECT_TRUE(isinf(micros_m_pow(1.0000001, 1e300)) && errno == ERANGE);
    errno = 0;
    EXPECT_TRUE(micros_m_pow(0.5, 1e300) == 0.0 && errno == ERANGE);

    /* errno = EDOM / ERANGE completeness checks */
    errno = 0;
    (void)micros_m_llround((double)NAN);
    EXPECT_TRUE(errno == EDOM);
    errno = 0;
    (void)micros_m_llrint((double)INFINITY);
    EXPECT_TRUE(errno == EDOM);
    errno = 0;
    (void)micros_m_nextafter(0.0, 1.0);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_fdim(DBL_MAX, -DBL_MAX);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_lgamma(1e308);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_tgamma(1e-320);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_sinhf(100.0f);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_tgammaf(40.0f);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_erfcf(15.0f);
    EXPECT_TRUE(errno == ERANGE);
    errno = 0;
    (void)micros_m_exp2f(-149.9f);
    EXPECT_TRUE(errno == ERANGE);
    return 0;
}

struct str_sink {
    char buf[1200];
    size_t pos;
};

static void sink_emit(void *ctx, char c)
{
    struct str_sink *s = (struct str_sink *)ctx;

    if (s->pos + 1 < sizeof(s->buf)) {
        s->buf[s->pos++] = c;
    }
}

static int check_fmt(double x, char spec, int prec, unsigned int flags, int width, const char *cfmt)
{
    struct str_sink s = {.pos = 0};
    char ref[1200];

    micros_fpfmt_format_f64(d2u(x), spec, prec, flags, width, sink_emit, &s);
    s.buf[s.pos] = '\0';
    (void)snprintf(ref, sizeof(ref), cfmt, x);
    if (strcmp(s.buf, ref) != 0) {
        fprintf(stderr, "FMT MISMATCH fmt='%s' got='%s' ref='%s'\n", cfmt, s.buf, ref);
        return 1;
    }
    return 0;
}

static int test_fpfmt_and_strtod(void)
{
    EXPECT_TRUE(check_fmt(0.0, 'f', 6, 0, 0, "%.6f") == 0);
    EXPECT_TRUE(check_fmt(-0.0, 'f', 2, 0, 0, "%.2f") == 0);
    EXPECT_TRUE(check_fmt(3.141592653589793, 'f', 6, 0, 0, "%.6f") == 0);
    EXPECT_TRUE(check_fmt(3.141592653589793, 'f', 2, MICROS_FPFMT_PLUS, 8, "%+8.2f") == 0);
    EXPECT_TRUE(check_fmt(9.999, 'f', 2, 0, 0, "%.2f") == 0);
    EXPECT_TRUE(check_fmt(123456.789, 'e', 4, 0, 0, "%.4e") == 0);
    EXPECT_TRUE(check_fmt(0.000123456, 'e', 3, 0, 0, "%.3e") == 0);
    EXPECT_TRUE(check_fmt(0.000123456, 'g', 4, 0, 0, "%.4g") == 0);
    EXPECT_TRUE(check_fmt(0.0000123456, 'g', 4, 0, 0, "%.4g") == 0);
    EXPECT_TRUE(check_fmt(12.5, 'g', 6, 0, 0, "%.6g") == 0);
    EXPECT_TRUE(check_fmt(12.0, 'g', 6, MICROS_FPFMT_HASH, 0, "%#.6g") == 0);
    EXPECT_TRUE(check_fmt(1.5, 'a', -1, 0, 0, "%a") == 0);
    EXPECT_TRUE(check_fmt(-0.0, 'a', -1, 0, 0, "%a") == 0);
    EXPECT_TRUE(check_fmt((double)INFINITY, 'f', 2, 0, 6, "%6.2f") == 0);
    EXPECT_TRUE(check_fmt(-(double)INFINITY, 'F', 2, 0, 0, "%.2F") == 0);
    EXPECT_TRUE(check_fmt((double)NAN, 'f', 2, 0, 0, "%.2f") == 0);
    EXPECT_TRUE(check_fmt((double)NAN, 'E', 2, 0, 0, "%.2E") == 0);
    /* Exact 1074-digit subnormal formatting for DBL_TRUE_MIN (2^-1074) */
    EXPECT_TRUE(check_fmt(u2d(UINT64_C(1)), 'f', 1074, 0, 0, "%.1074f") == 0);

    /* Pure-integer IEEE binary128 -> binary64 helper checks (%Lf) */
    /* binary128 2^-1074: exp = 16383 - 1074 = 15309 = 0x3bcd */
    EXPECT_TRUE(micros_fpfmt_f128_to_f64_bits(0ULL, UINT64_C(0x3bcd000000000000)) == UINT64_C(1));
    /* binary128 1.5: exp = 16383 = 0x3fff, frac_hi = 0x800000000000 */
    EXPECT_TRUE(micros_fpfmt_f128_to_f64_bits(0ULL, UINT64_C(0x3fff800000000000)) == d2u(1.5));
    /* binary128 -0.0 */
    EXPECT_TRUE(micros_fpfmt_f128_to_f64_bits(0ULL, UINT64_C(0x8000000000000000)) == UINT64_C(0x8000000000000000));

    static const char *const parse_cases[] = {
        "0", "-0.0", "1.0", "3.141592653589793", "-2.718281828459045",
        "1e20", "1.2345678901234567e-100", "1.7976931348623157e+308",
        "2.2250738585072014e-308", "5e-324", "0x1.8p+1", "-0x1.921fb54442d18p+1",
        "inf", "-INFINITY", "nan", "  +42.5xyz", "1.5ex",
        /* >27-digit exact dyadic rationals & tie-to-even midpoint */
        "1.00000000000000033306690738754696212708950042724609375",
        "1.0000000000000002220446049250313080847263336181640625",
        "1.1102230246251565404236316680908203125e-16",
    };

    for (size_t i = 0; i < sizeof(parse_cases) / sizeof(parse_cases[0]); ++i) {
        char *ref_end = NULL;
        const char *got_end = NULL;
        bool erange = false;
        struct micros_fenv_state env = {.round = MICROS_FE_TONEAREST, .excepts = 0};
        double ref = strtod(parse_cases[i], &ref_end);
        uint64_t got_bits = micros_fpfmt_strtod_bits(parse_cases[i], &got_end, &erange, &env);

        EXPECT_TRUE(got_end == ref_end);
        EXPECT_TRUE(f64_bits_match(got_bits, d2u(ref)));
    }
    /* Exactness check (zero FE_INEXACT) and FE_DOWNWARD on 54-digit exact dyadic 1 + 2^-52 */
    {
        bool er = false;
        const char *end = NULL;
        struct micros_fenv_state env = {.round = MICROS_FE_DOWNWARD, .excepts = 0};
        uint64_t b = micros_fpfmt_strtod_bits(
            "1.0000000000000002220446049250313080847263336181640625", &end, &er, &env
        );

        EXPECT_TRUE(b == UINT64_C(0x3ff0000000000001) && env.excepts == 0 && !er);
    }
    /* Single-rounded strtof check against double-rounding midpoint counterexample */
    {
        static const char *const f32_cases[] = {
            "0x1.0000017ffffffffffffcp0",
            "0x1.000002ffffffffffffcp0",
        };

        for (size_t i = 0; i < sizeof(f32_cases) / sizeof(f32_cases[0]); ++i) {
            bool er = false;
            const char *end = NULL;
            struct micros_fenv_state env = {.round = MICROS_FE_TONEAREST, .excepts = 0};
            uint32_t fbits = micros_fpfmt_strtof_bits(f32_cases[i], &end, &er, &env);
            char *ref_end = NULL;
            float ref_f = strtof(f32_cases[i], &ref_end);

            EXPECT_TRUE(end == ref_end && fbits == f2u(ref_f));
        }
    }
    /* Overflow & underflow ERANGE checks */
    {
        bool er = false;
        const char *end = NULL;
        struct micros_fenv_state env = {.round = MICROS_FE_TONEAREST, .excepts = 0};
        uint64_t ov = micros_fpfmt_strtod_bits("1e500", &end, &er, &env);

        EXPECT_TRUE(er && ov == UINT64_C(0x7ff0000000000000));
        er = false;
        uint64_t uv = micros_fpfmt_strtod_bits("1e-500", &end, &er, &env);

        EXPECT_TRUE(er && uv == 0ULL);
    }
    return 0;
}

int main(void)
{
    if (test_softfp_differential() != 0) return 1;
    if (test_math_differential() != 0) return 1;
    if (test_fpfmt_and_strtod() != 0) return 1;
    printf("MICROS_POSIX_MATH_HOST_TEST_PASS\n");
    return 0;
}
