#include "lib/posix/posix_softfp_core.h"

#ifdef MICROS_HOST_MATH_TEST
#include "lib/posix/posix_math_host.h"
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define M_FN(name) micros_m_##name
static struct micros_fenv_state host_test_fenv = {MICROS_FE_TONEAREST, 0};
static struct micros_fenv_state *math_fenv(void) { return &host_test_fenv; }
#define M_HUGE_VAL (__builtin_huge_val())
#define M_HUGE_VALF (__builtin_huge_valf())
#define M_INF (__builtin_inff())
#define M_NAN (__builtin_nanf(""))
#define M_FP_NAN 0
#define M_FP_INFINITE 1
#define M_FP_ZERO 2
#define M_FP_SUBNORMAL 3
#define M_FP_NORMAL 4
#define M_FP_ILOGB0 (-2147483647 - 1)
#define M_FP_ILOGBNAN (-2147483647 - 1)
int micros_m_signgam = 0;
#define M_SIGNGAM micros_m_signgam
#else
#include "lib/posix/posix_internal.h"
#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define M_FN(name) name
static struct micros_fenv_state *math_fenv(void) { return micros_posix_fenv_current(); }
#define M_HUGE_VAL HUGE_VAL
#define M_HUGE_VALF HUGE_VALF
#define M_INF INFINITY
#define M_NAN NAN
#define M_FP_NAN FP_NAN
#define M_FP_INFINITE FP_INFINITE
#define M_FP_ZERO FP_ZERO
#define M_FP_SUBNORMAL FP_SUBNORMAL
#define M_FP_NORMAL FP_NORMAL
#define M_FP_ILOGB0 FP_ILOGB0
#define M_FP_ILOGBNAN FP_ILOGBNAN
int signgam = 0;
#define M_SIGNGAM signgam
#endif

static uint64_t d2u(double x)
{
    uint64_t u;

    memcpy(&u, &x, sizeof(u));
    return u;
}

static double u2d(uint64_t u)
{
    double x;

    memcpy(&x, &u, sizeof(x));
    return x;
}

static uint32_t f2u(float x)
{
    uint32_t u;

    memcpy(&u, &x, sizeof(u));
    return u;
}

static float u2f(uint32_t u)
{
    float x;

    memcpy(&x, &u, sizeof(x));
    return x;
}

static void raise_ex(uint32_t ex)
{
    struct micros_fenv_state *st = math_fenv();

    if (st != NULL) {
        st->excepts |= (ex & MICROS_FE_ALL_EXCEPT);
    }
}

static bool d_isnan(double x)
{
    uint64_t u = d2u(x) & UINT64_C(0x7fffffffffffffff);

    return u > UINT64_C(0x7ff0000000000000);
}

static bool d_isinf(double x)
{
    return (d2u(x) & UINT64_C(0x7fffffffffffffff)) == UINT64_C(0x7ff0000000000000);
}

static bool d_signbit(double x)
{
    return (d2u(x) >> 63) != 0;
}

static bool f_isnan(float x)
{
    return (f2u(x) & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000);
}

static bool f_isinf(float x)
{
    return (f2u(x) & UINT32_C(0x7fffffff)) == UINT32_C(0x7f800000);
}

static bool f_signbit(float x)
{
    return (f2u(x) >> 31) != 0;
}

/* Forward declarations for internal reuse under M_FN */
double M_FN(fabs)(double x);
float M_FN(fabsf)(float x);
double M_FN(copysign)(double x, double y);
float M_FN(copysignf)(float x, float y);
double M_FN(frexp)(double value, int *exp);
double M_FN(scalbn)(double x, int n);
double M_FN(floor)(double x);
double M_FN(ceil)(double x);
double M_FN(trunc)(double x);
double M_FN(round)(double x);
double M_FN(rint)(double x);
double M_FN(fmod)(double x, double y);
double M_FN(sqrt)(double x);
double M_FN(exp)(double x);
double M_FN(expm1)(double x);
double M_FN(log)(double x);
double M_FN(log1p)(double x);
double M_FN(sin)(double x);
double M_FN(cos)(double x);
double M_FN(atan)(double x);
double M_FN(atan2)(double y, double x);
double M_FN(lgamma)(double x);
double M_FN(tgamma)(double x);

int M_FN(__micros_fpclassifyf)(float x);
int M_FN(__micros_fpclassifyd)(double x);
int M_FN(__micros_signbitf)(float x);
int M_FN(__micros_signbitd)(double x);

int M_FN(__micros_fpclassifyf)(float x)
{
    uint32_t u = f2u(x) & UINT32_C(0x7fffffff);

    if (u == 0) return M_FP_ZERO;
    if (u < UINT32_C(0x00800000)) return M_FP_SUBNORMAL;
    if (u < UINT32_C(0x7f800000)) return M_FP_NORMAL;
    if (u == UINT32_C(0x7f800000)) return M_FP_INFINITE;
    return M_FP_NAN;
}

int M_FN(__micros_fpclassifyd)(double x)
{
    uint64_t u = d2u(x) & UINT64_C(0x7fffffffffffffff);

    if (u == 0) return M_FP_ZERO;
    if (u < UINT64_C(0x0010000000000000)) return M_FP_SUBNORMAL;
    if (u < UINT64_C(0x7ff0000000000000)) return M_FP_NORMAL;
    if (u == UINT64_C(0x7ff0000000000000)) return M_FP_INFINITE;
    return M_FP_NAN;
}

int M_FN(__micros_signbitf)(float x)
{
    return (int)(f2u(x) >> 31);
}

int M_FN(__micros_signbitd)(double x)
{
    return (int)(d2u(x) >> 63);
}

/* ---------- Manipulation & classification ---------- */

double M_FN(fabs)(double x)
{
    return u2d(d2u(x) & UINT64_C(0x7fffffffffffffff));
}

float M_FN(fabsf)(float x)
{
    return u2f(f2u(x) & UINT32_C(0x7fffffff));
}

double M_FN(copysign)(double x, double y)
{
    return u2d((d2u(x) & UINT64_C(0x7fffffffffffffff)) | (d2u(y) & UINT64_C(0x8000000000000000)));
}

float M_FN(copysignf)(float x, float y)
{
    return u2f((f2u(x) & UINT32_C(0x7fffffff)) | (f2u(y) & UINT32_C(0x80000000)));
}

double M_FN(nan)(const char *tagp)
{
    (void)tagp;
    return u2d(UINT64_C(0x7ff8000000000000));
}

float M_FN(nanf)(const char *tagp)
{
    (void)tagp;
    return u2f(UINT32_C(0x7fc00000));
}

double M_FN(nextafter)(double x, double y)
{
    if (d_isnan(x)) return x;
    if (d_isnan(y)) return y;
    if (x == y) return y;
    uint64_t ux = d2u(x);
    uint64_t mag = ux & UINT64_C(0x7fffffffffffffff);

    if (mag == 0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return u2d((d2u(y) & UINT64_C(0x8000000000000000)) | UINT64_C(1));
    }
    bool inc = (x > 0.0) ? (y > x) : (y < x);

    if (inc) {
        ++ux;
    } else {
        --ux;
    }
    uint64_t exp = ux & UINT64_C(0x7ff0000000000000);

    if (exp == UINT64_C(0x7ff0000000000000)) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
    } else if (exp == 0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
    }
    return u2d(ux);
}

float M_FN(nextafterf)(float x, float y)
{
    if (f_isnan(x)) return x;
    if (f_isnan(y)) return y;
    if (x == y) return y;
    uint32_t ux = f2u(x);
    uint32_t mag = ux & UINT32_C(0x7fffffff);

    if (mag == 0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return u2f((f2u(y) & UINT32_C(0x80000000)) | UINT32_C(1));
    }
    bool inc = (x > 0.0f) ? (y > x) : (y < x);

    if (inc) ++ux;
    else --ux;
    uint32_t exp = ux & UINT32_C(0x7f800000);

    if (exp == UINT32_C(0x7f800000)) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
    } else if (exp == 0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
    }
    return u2f(ux);
}

double M_FN(nexttoward)(double x, long double y)
{
    double dy = (double)y;

    if (d_isnan(x)) return x;
    if (d_isnan(dy)) return dy;
    if ((long double)x == y) return dy;
    if ((long double)x < y) return M_FN(nextafter)(x, (double)M_INF);
    return M_FN(nextafter)(x, -(double)M_INF);
}

float M_FN(nexttowardf)(float x, long double y)
{
    double dy = (double)y;

    if (f_isnan(x)) return x;
    if (d_isnan(dy)) return (float)dy;
    if ((long double)x == y) return (float)y;
    if ((long double)x < y) return M_FN(nextafterf)(x, M_INF);
    return M_FN(nextafterf)(x, -M_INF);
}

double M_FN(frexp)(double value, int *exp)
{
    uint64_t u = d2u(value);
    int raw_exp = (int)((u >> 52) & 0x7ffU);
    uint64_t frac = u & UINT64_C(0x000fffffffffffff);

    if (raw_exp == 0x7ff || (raw_exp == 0 && frac == 0)) {
        if (exp != NULL) *exp = 0;
        return value;
    }
    int e;

    if (raw_exp == 0) {
        int shift = 0;
        uint64_t m = frac;

        while ((m & UINT64_C(0x0010000000000000)) == 0) {
            m <<= 1;
            ++shift;
        }
        e = 1 - shift - 1022;
        frac = m & UINT64_C(0x000fffffffffffff);
    } else {
        e = raw_exp - 1022;
    }
    if (exp != NULL) *exp = e;
    return u2d((u & UINT64_C(0x8000000000000000)) | (UINT64_C(1022) << 52) | frac);
}

float M_FN(frexpf)(float value, int *exp)
{
    double r = M_FN(frexp)((double)value, exp);

    return (float)r;
}

double M_FN(scalbn)(double x, int n)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0 || n == 0) {
        return x;
    }
    uint64_t u = d2u(x);
    uint64_t sign = u >> 63;
    int raw_exp = (int)((u >> 52) & 0x7ffU);
    uint64_t frac = u & UINT64_C(0x000fffffffffffff);

    if (raw_exp == 0) {
        int shift = 0;

        while ((frac & UINT64_C(0x0010000000000000)) == 0) {
            frac <<= 1;
            ++shift;
        }
        raw_exp = 1 - shift;
        frac &= UINT64_C(0x000fffffffffffff);
    }
    int64_t new_exp = (int64_t)raw_exp + (int64_t)n;

    if (new_exp > 2050) {
        new_exp = 2050;
    } else if (new_exp < -100) {
        new_exp = -100;
    }
    uint64_t sig = (UINT64_C(0x0010000000000000) | frac) << 10;
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint64_t out = micros_sfp_f64_round_pack(sign, (int)new_exp, sig, &local);

    env->excepts |= local.excepts;
    if ((local.excepts & (MICROS_FE_OVERFLOW | MICROS_FE_UNDERFLOW)) != 0) {
        errno = ERANGE;
    }
    return u2d(out);
}

float M_FN(scalbnf)(float x, int n)
{
    if (f_isnan(x) || f_isinf(x) || x == 0.0f || n == 0) {
        return x;
    }
    uint32_t u = f2u(x);
    uint32_t sign = u >> 31;
    int raw_exp = (int)((u >> 23) & 0xffU);
    uint32_t frac = u & UINT32_C(0x007fffff);

    if (raw_exp == 0) {
        int shift = 0;

        while ((frac & UINT32_C(0x00800000)) == 0) {
            frac <<= 1;
            ++shift;
        }
        raw_exp = 1 - shift;
        frac &= UINT32_C(0x007fffff);
    }
    int64_t new_exp = (int64_t)raw_exp + (int64_t)n;

    if (new_exp > 300) {
        new_exp = 300;
    } else if (new_exp < -60) {
        new_exp = -60;
    }
    uint32_t sig = (UINT32_C(0x00800000) | frac) << 7;
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint32_t out = micros_sfp_f32_round_pack(sign, (int)new_exp, sig, &local);

    env->excepts |= local.excepts;
    if ((local.excepts & (MICROS_FE_OVERFLOW | MICROS_FE_UNDERFLOW)) != 0) {
        errno = ERANGE;
    }
    return u2f(out);
}

double M_FN(scalbln)(double x, long n)
{
    if (n > 2100L) n = 2100L;
    if (n < -2100L) n = -2100L;
    return M_FN(scalbn)(x, (int)n);
}

float M_FN(scalblnf)(float x, long n)
{
    if (n > 300L) n = 300L;
    if (n < -300L) n = -300L;
    return M_FN(scalbnf)(x, (int)n);
}

double M_FN(ldexp)(double x, int exp) { return M_FN(scalbn)(x, exp); }
float M_FN(ldexpf)(float x, int exp) { return M_FN(scalbnf)(x, exp); }

int M_FN(ilogb)(double x)
{
    if (d_isnan(x)) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return M_FP_ILOGBNAN;
    }
    if (x == 0.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return M_FP_ILOGB0;
    }
    if (d_isinf(x)) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return INT_MAX;
    }
    int e = 0;

    (void)M_FN(frexp)(x, &e);
    return e - 1;
}

int M_FN(ilogbf)(float x)
{
    return M_FN(ilogb)((double)x);
}

double M_FN(logb)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return -(double)M_INF;
    }
    if (d_isinf(x)) return (double)M_INF;
    int e = 0;

    (void)M_FN(frexp)(x, &e);
    return (double)(e - 1);
}

float M_FN(logbf)(float x)
{
    return (float)M_FN(logb)((double)x);
}

double M_FN(modf)(double x, double *iptr)
{
    if (d_isnan(x)) {
        if (iptr != NULL) *iptr = x;
        return x;
    }
    if (d_isinf(x)) {
        if (iptr != NULL) *iptr = x;
        return M_FN(copysign)(0.0, x);
    }
    double t = M_FN(trunc)(x);

    if (iptr != NULL) *iptr = t;
    double frac = x - t;

    return M_FN(copysign)(frac, x);
}

float M_FN(modff)(float x, float *iptr)
{
    double di = 0.0;
    double df = M_FN(modf)((double)x, &di);

    if (iptr != NULL) *iptr = (float)di;
    return (float)df;
}

/* ---------- Rounding, remainder, min/max, fma ---------- */

double M_FN(trunc)(double x)
{
    uint64_t u = d2u(x);
    int exp = (int)((u >> 52) & 0x7ffU) - 1023;

    if (exp >= 52) return x;
    if (exp < 0) return u2d(u & UINT64_C(0x8000000000000000));
    uint64_t mask = (UINT64_C(1) << (52 - exp)) - 1ULL;

    return u2d(u & ~mask);
}

float M_FN(truncf)(float x)
{
    return (float)M_FN(trunc)((double)x);
}

double M_FN(floor)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    double t = M_FN(trunc)(x);

    if (t > x) return t - 1.0;
    return t;
}

float M_FN(floorf)(float x)
{
    return (float)M_FN(floor)((double)x);
}

double M_FN(ceil)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    double t = M_FN(trunc)(x);

    if (t < x) return t + 1.0;
    return t;
}

float M_FN(ceilf)(float x)
{
    return (float)M_FN(ceil)((double)x);
}

double M_FN(round)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);
    double t = M_FN(trunc)(ax);
    double r = (ax - t >= 0.5) ? (t + 1.0) : t;

    return M_FN(copysign)(r, x);
}

float M_FN(roundf)(float x)
{
    return (float)M_FN(round)((double)x);
}

static double rint_impl(double x, bool raise_inexact)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    uint32_t rm = math_fenv()->round;
    double r;

    switch (rm) {
    case MICROS_FE_TOWARDZERO:
        r = M_FN(trunc)(x);
        break;
    case MICROS_FE_DOWNWARD:
        r = M_FN(floor)(x);
        break;
    case MICROS_FE_UPWARD:
        r = M_FN(ceil)(x);
        break;
    case MICROS_FE_TONEAREST:
    default: {
        double ax = M_FN(fabs)(x);
        double t = M_FN(trunc)(ax);
        double diff = ax - t;

        if (diff > 0.5) {
            r = t + 1.0;
        } else if (diff < 0.5) {
            r = t;
        } else {
            /* Tie to even: check if t is odd (only possible if t < 2^52). */
            uint64_t ti = (ax < 4503599627370496.0) ? (uint64_t)t : 0ULL;

            r = (ti & 1ULL) != 0 ? (t + 1.0) : t;
        }
        r = M_FN(copysign)(r, x);
        break;
    }
    }
    if (raise_inexact && r != x) {
        raise_ex(MICROS_FE_INEXACT);
    }
    return r;
}

double M_FN(rint)(double x) { return rint_impl(x, true); }
float M_FN(rintf)(float x) { return (float)rint_impl((double)x, true); }
double M_FN(nearbyint)(double x) { return rint_impl(x, false); }
float M_FN(nearbyintf)(float x) { return (float)rint_impl((double)x, false); }

long long M_FN(llround)(double x)
{
    double r = M_FN(round)(x);

    if (d_isnan(r) || r >= 9223372036854775808.0 || r < -9223372036854775808.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return r < 0.0 ? LLONG_MIN : LLONG_MAX;
    }
    return (long long)r;
}

long long M_FN(llroundf)(float x) { return M_FN(llround)((double)x); }
long M_FN(lround)(double x) { return (long)M_FN(llround)(x); }
long M_FN(lroundf)(float x) { return (long)M_FN(llround)((double)x); }

long long M_FN(llrint)(double x)
{
    double r = M_FN(rint)(x);

    if (d_isnan(r) || r >= 9223372036854775808.0 || r < -9223372036854775808.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return r < 0.0 ? LLONG_MIN : LLONG_MAX;
    }
    return (long long)r;
}

long long M_FN(llrintf)(float x) { return M_FN(llrint)((double)x); }
long M_FN(lrint)(double x) { return (long)M_FN(llrint)(x); }
long M_FN(lrintf)(float x) { return (long)M_FN(llrint)((double)x); }

double M_FN(fmod)(double x, double y)
{
    if (d_isnan(x) || d_isnan(y)) return x + y;
    if (d_isinf(x) || y == 0.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(y) || x == 0.0) return x;

    uint64_t sign = d2u(x) & UINT64_C(0x8000000000000000);
    double ax = M_FN(fabs)(x);
    double ay = M_FN(fabs)(y);

    if (ax < ay) return x;
    if (ax == ay) return u2d(sign);

    /* Bit-exact binary long division on unpacked significands. */
    int ex = 0;
    int ey = 0;
    double mx_d = M_FN(frexp)(ax, &ex);
    double my_d = M_FN(frexp)(ay, &ey);
    uint64_t mx = (d2u(mx_d) & UINT64_C(0x000fffffffffffff)) | UINT64_C(0x0010000000000000);
    uint64_t my = (d2u(my_d) & UINT64_C(0x000fffffffffffff)) | UINT64_C(0x0010000000000000);
    int diff = ex - ey;

    while (diff > 0) {
        if (mx >= my) mx -= my;
        mx <<= 1;
        --diff;
    }
    if (mx >= my) mx -= my;
    if (mx == 0) return u2d(sign);
    int shift = 0;

    while ((mx & UINT64_C(0x0010000000000000)) == 0) {
        mx <<= 1;
        ++shift;
    }
    double res = M_FN(scalbn)(u2d((UINT64_C(1022) << 52) | (mx & UINT64_C(0x000fffffffffffff))), ey - shift);

    return u2d(sign | d2u(res));
}

float M_FN(fmodf)(float x, float y) { return (float)M_FN(fmod)((double)x, (double)y); }

double M_FN(remquo)(double x, double y, int *quo)
{
    if (quo != NULL) *quo = 0;
    if (d_isnan(x) || d_isnan(y)) return x + y;
    if (d_isinf(x) || y == 0.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(y) || x == 0.0) return x;

    bool qneg = d_signbit(x) != d_signbit(y);
    bool xneg = d_signbit(x);
    double ax = M_FN(fabs)(x);
    double ay = M_FN(fabs)(y);

    /* Exact binary division tracking low 3 bits of quotient. */
    uint32_t q = 0;

    if (ax >= ay) {
        int ex = 0;
        int ey = 0;
        double mx_d = M_FN(frexp)(ax, &ex);
        double my_d = M_FN(frexp)(ay, &ey);
        uint64_t mx = (d2u(mx_d) & UINT64_C(0x000fffffffffffff)) | UINT64_C(0x0010000000000000);
        uint64_t my = (d2u(my_d) & UINT64_C(0x000fffffffffffff)) | UINT64_C(0x0010000000000000);
        int diff = ex - ey;

        while (diff > 0) {
            q <<= 1;
            if (mx >= my) {
                mx -= my;
                q |= 1U;
            }
            mx <<= 1;
            --diff;
        }
        q <<= 1;
        if (mx >= my) {
            mx -= my;
            q |= 1U;
        }
        if (mx == 0) {
            ax = 0.0;
        } else {
            int shift = 0;

            while ((mx & UINT64_C(0x0010000000000000)) == 0) {
                mx <<= 1;
                ++shift;
            }
            ax = M_FN(scalbn)(u2d((UINT64_C(1022) << 52) | (mx & UINT64_C(0x000fffffffffffff))), ey - shift);
        }
    }
    bool gt_half;
    bool eq_half;

    if (ay < u2d(UINT64_C(0x0020000000000000))) {
        double two_ax = ax + ax;

        gt_half = two_ax > ay;
        eq_half = two_ax == ay;
    } else {
        double half_y = ay * 0.5;

        gt_half = ax > half_y;
        eq_half = ax == half_y;
    }
    if (gt_half || (eq_half && (q & 1U) != 0)) {
        ax -= ay;
        ++q;
    }
    if (quo != NULL) {
        int iq = (int)(q & 0x7fffffffU);

        *quo = qneg ? -iq : iq;
    }
    return xneg ? -ax : ax;
}

float M_FN(remquof)(float x, float y, int *quo) { return (float)M_FN(remquo)((double)x, (double)y, quo); }
double M_FN(remainder)(double x, double y) { int q; return M_FN(remquo)(x, y, &q); }
float M_FN(remainderf)(float x, float y) { int q; return M_FN(remquof)(x, y, &q); }

double M_FN(fmin)(double x, double y)
{
    if (d_isnan(x)) return y;
    if (d_isnan(y)) return x;
    if (x == 0.0 && y == 0.0) return d_signbit(x) ? x : y;
    return x < y ? x : y;
}

float M_FN(fminf)(float x, float y)
{
    if (f_isnan(x)) return y;
    if (f_isnan(y)) return x;
    if (x == 0.0f && y == 0.0f) return f_signbit(x) ? x : y;
    return x < y ? x : y;
}

double M_FN(fmax)(double x, double y)
{
    if (d_isnan(x)) return y;
    if (d_isnan(y)) return x;
    if (x == 0.0 && y == 0.0) return d_signbit(x) ? y : x;
    return x > y ? x : y;
}

float M_FN(fmaxf)(float x, float y)
{
    if (f_isnan(x)) return y;
    if (f_isnan(y)) return x;
    if (x == 0.0f && y == 0.0f) return f_signbit(x) ? y : x;
    return x > y ? x : y;
}

double M_FN(fdim)(double x, double y)
{
    if (d_isnan(x) || d_isnan(y)) return x + y;
    if (!(x > y)) return 0.0;
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint64_t r = micros_sfp_f64_sub(d2u(x), d2u(y), &local);

    env->excepts |= local.excepts;
    if ((local.excepts & MICROS_FE_OVERFLOW) != 0) {
        errno = ERANGE;
    }
    return u2d(r);
}

float M_FN(fdimf)(float x, float y)
{
    if (f_isnan(x) || f_isnan(y)) return x + y;
    if (!(x > y)) return 0.0f;
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint32_t r = micros_sfp_f32_sub(f2u(x), f2u(y), &local);

    env->excepts |= local.excepts;
    if ((local.excepts & MICROS_FE_OVERFLOW) != 0) {
        errno = ERANGE;
    }
    return u2f(r);
}

double M_FN(fma)(double x, double y, double z)
{
    return u2d(micros_sfp_f64_fma(d2u(x), d2u(y), d2u(z), math_fenv()));
}

float M_FN(fmaf)(float x, float y, float z)
{
    return u2f(micros_sfp_f32_fma(f2u(x), f2u(y), f2u(z), math_fenv()));
}

/* ---------- Roots, powers, exponential & logarithmic ---------- */

double M_FN(sqrt)(double x)
{
    if (x < 0.0) {
        errno = EDOM;
    }
    return u2d(micros_sfp_f64_sqrt(d2u(x), math_fenv()));
}

float M_FN(sqrtf)(float x)
{
    if (x < 0.0f) {
        errno = EDOM;
    }
    return u2f(micros_sfp_f32_sqrt(f2u(x), math_fenv()));
}

double M_FN(cbrt)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    bool neg = d_signbit(x);
    double ax = M_FN(fabs)(x);
    int e = 0;
    double m = M_FN(frexp)(ax, &e);
    int q = e >= 0 ? (e / 3) : -((-e + 2) / 3);
    int rem = e - 3 * q;

    if (rem == 1) m *= 2.0;
    else if (rem == 2) m *= 4.0;
    /* m in [0.5, 4.0); initial guess + 5 Halley/Newton iterations for full 53-bit precision */
    double y = 0.5 + 0.5 * m;

    for (int i = 0; i < 6; ++i) {
        double y2 = y * y;
        double y3 = y2 * y;

        y = y * (y3 + 2.0 * m) / (2.0 * y3 + m);
    }
    double r = M_FN(scalbn)(y, q);

    return neg ? -r : r;
}

float M_FN(cbrtf)(float x) { return (float)M_FN(cbrt)((double)x); }

static float narrow_f64_to_f32_erange(double d, bool finite_input)
{
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint32_t fbits = micros_sfp_f64_to_f32(d2u(d), &local);

    env->excepts |= local.excepts;
    if (finite_input && (local.excepts & (MICROS_FE_OVERFLOW | MICROS_FE_UNDERFLOW)) != 0) {
        errno = ERANGE;
    }
    return u2f(fbits);
}

double M_FN(hypot)(double x, double y)
{
    /* POSIX: hypot(Inf, NaN) == +Inf */
    if (d_isinf(x) || d_isinf(y)) return (double)M_INF;
    if (d_isnan(x) || d_isnan(y)) return x + y;
    double ax = M_FN(fabs)(x);
    double ay = M_FN(fabs)(y);

    if (ax < ay) {
        double t = ax; ax = ay; ay = t;
    }
    if (ax == 0.0) return 0.0;
    double ratio = ay / ax;
    double s = M_FN(sqrt)(1.0 + ratio * ratio);
    struct micros_fenv_state *env = math_fenv();
    struct micros_fenv_state local = {.round = env->round, .excepts = 0};
    uint64_t rbits = micros_sfp_f64_mul(d2u(ax), d2u(s), &local);

    env->excepts |= local.excepts;
    if ((local.excepts & MICROS_FE_OVERFLOW) != 0) {
        errno = ERANGE;
    }
    return u2d(rbits);
}

float M_FN(hypotf)(float x, float y)
{
    if (f_isinf(x) || f_isinf(y)) return M_INF;
    if (f_isnan(x) || f_isnan(y)) return x + y;
    return narrow_f64_to_f32_erange(M_FN(hypot)((double)x, (double)y), true);
}

static const double FULL_LN2 = 6.93147180559945309417e-01;
static const double LN2_HI = 6.93147180369123816490e-01;
static const double LN2_LO = 1.90821492927058770002e-10;
static const double INV_LN2 = 1.44269504088896338700e+00;

static double exp_kernel(double r)
{
    /* Degree-13 Taylor polynomial on |r| <= 0.347 (error < 0.05 ULP). */
    double p = 1.0 / 6227020800.0; /* 1/13! */

    p = p * r + 1.0 / 479001600.0;
    p = p * r + 1.0 / 39916800.0;
    p = p * r + 1.0 / 3628800.0;
    p = p * r + 1.0 / 362880.0;
    p = p * r + 1.0 / 40320.0;
    p = p * r + 1.0 / 5040.0;
    p = p * r + 1.0 / 720.0;
    p = p * r + 1.0 / 120.0;
    p = p * r + 1.0 / 24.0;
    p = p * r + 1.0 / 6.0;
    p = p * r + 0.5;
    return r + r * r * p;
}

static double exp_scaled(double x, int extra_exp2)
{
    double hi_lim = 709.78271289338397 - (double)extra_exp2 * FULL_LN2;
    double lo_lim = -745.13321910194122 - (double)extra_exp2 * FULL_LN2;

    if (x > hi_lim) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return M_HUGE_VAL;
    }
    if (x < lo_lim) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return 0.0;
    }
    int k = (int)M_FN(round)(x * INV_LN2);
    double r = (x - (double)k * LN2_HI) - (double)k * LN2_LO;
    double y = 1.0 + exp_kernel(r);

    return M_FN(scalbn)(y, k + extra_exp2);
}

double M_FN(exp)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) return 1.0;
    if (d_isinf(x)) return d_signbit(x) ? 0.0 : x;
    return exp_scaled(x, 0);
}

float M_FN(expf)(float x)
{
    if (f_isnan(x)) return x;
    if (x == 0.0f) return 1.0f;
    if (f_isinf(x)) return f_signbit(x) ? 0.0f : x;
    return narrow_f64_to_f32_erange(M_FN(exp)((double)x), true);
}

double M_FN(exp2)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) return 1.0;
    if (d_isinf(x)) return d_signbit(x) ? 0.0 : x;
    if (x >= 1024.0) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return M_HUGE_VAL;
    }
    if (x <= -1075.0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return 0.0;
    }
    int k = (int)M_FN(round)(x);
    double f = x - (double)k;
    double r = f * LN2_HI + f * LN2_LO;

    return M_FN(scalbn)(1.0 + exp_kernel(r), k);
}

float M_FN(exp2f)(float x)
{
    if (f_isnan(x)) return x;
    if (x == 0.0f) return 1.0f;
    if (f_isinf(x)) return f_signbit(x) ? 0.0f : x;
    return narrow_f64_to_f32_erange(M_FN(exp2)((double)x), true);
}

double M_FN(expm1)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    if (d_isinf(x)) return d_signbit(x) ? -1.0 : x;
    if (M_FN(fabs)(x) < 0.34657359027997265) {
        return exp_kernel(x);
    }
    if (x < -56.0) return -1.0;
    return M_FN(exp)(x) - 1.0;
}

float M_FN(expm1f)(float x)
{
    if (f_isnan(x) || x == 0.0f) return x;
    if (f_isinf(x)) return f_signbit(x) ? -1.0f : x;
    return narrow_f64_to_f32_erange(M_FN(expm1)((double)x), true);
}

static double log_reduced(double m)
{
    /* m in [sqrt(0.5), sqrt(2)]: s = (m - 1) / (m + 1), |s| <= 0.1716 */
    double s = (m - 1.0) / (m + 1.0);
    double s2 = s * s;
    double p = 1.0 / 19.0;

    p = p * s2 + 1.0 / 17.0;
    p = p * s2 + 1.0 / 15.0;
    p = p * s2 + 1.0 / 13.0;
    p = p * s2 + 1.0 / 11.0;
    p = p * s2 + 1.0 / 9.0;
    p = p * s2 + 1.0 / 7.0;
    p = p * s2 + 1.0 / 5.0;
    p = p * s2 + 1.0 / 3.0;
    return 2.0 * s * (1.0 + s2 * p);
}

double M_FN(log)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return -(double)M_INF;
    }
    if (x < 0.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(x)) return x;
    if (x == 1.0) return 0.0;
    int k = 0;
    double m = M_FN(frexp)(x, &k);

    if (m < 0.70710678118654752440) {
        m *= 2.0;
        --k;
    }
    return ((double)k * LN2_LO + log_reduced(m)) + (double)k * LN2_HI;
}

float M_FN(logf)(float x) { return (float)M_FN(log)((double)x); }

double M_FN(log2)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return -(double)M_INF;
    }
    if (x < 0.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(x)) return x;
    if (x == 1.0) return 0.0;
    int k = 0;
    double m = M_FN(frexp)(x, &k);

    if (m < 0.70710678118654752440) {
        m *= 2.0;
        --k;
    }
    return (double)k + log_reduced(m) * INV_LN2;
}

float M_FN(log2f)(float x) { return (float)M_FN(log2)((double)x); }

double M_FN(log10)(double x)
{
    return M_FN(log)(x) * 0.43429448190325182765;
}

float M_FN(log10f)(float x) { return (float)M_FN(log10)((double)x); }

double M_FN(log1p)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    if (x == -1.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return -(double)M_INF;
    }
    if (x < -1.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(x)) return x;
    if (M_FN(fabs)(x) < 0.25) {
        double s = x / (2.0 + x);
        double s2 = s * s;
        double p = 1.0 / 19.0;

        p = p * s2 + 1.0 / 17.0;
        p = p * s2 + 1.0 / 15.0;
        p = p * s2 + 1.0 / 13.0;
        p = p * s2 + 1.0 / 11.0;
        p = p * s2 + 1.0 / 9.0;
        p = p * s2 + 1.0 / 7.0;
        p = p * s2 + 1.0 / 5.0;
        p = p * s2 + 1.0 / 3.0;
        return 2.0 * s * (1.0 + s2 * p);
    }
    return M_FN(log)(1.0 + x);
}

float M_FN(log1pf)(float x) { return (float)M_FN(log1p)((double)x); }

static bool is_odd_integer(double y)
{
    if (M_FN(fabs)(y) >= 9007199254740992.0) return false;
    double ty = M_FN(trunc)(y);

    if (ty != y) return false;
    return (((uint64_t)M_FN(fabs)(ty)) & 1ULL) != 0;
}

double M_FN(pow)(double x, double y)
{
    /* POSIX special values */
    if (y == 0.0 || x == 1.0) return 1.0;
    if (d_isnan(x) || d_isnan(y)) return x + y;
    if (d_isinf(y)) {
        double ax = M_FN(fabs)(x);

        if (ax == 1.0) return 1.0;
        if ((ax > 1.0) == (y > 0.0)) return (double)M_INF;
        return 0.0;
    }
    if (d_isinf(x)) {
        if (x > 0.0) return y > 0.0 ? (double)M_INF : 0.0;
        bool odd = is_odd_integer(y);

        if (y > 0.0) return odd ? -(double)M_INF : (double)M_INF;
        return odd ? -0.0 : 0.0;
    }
    if (x == 0.0) {
        bool odd = is_odd_integer(y);

        if (y < 0.0) {
            raise_ex(MICROS_FE_DIVBYZERO);
            errno = ERANGE;
            return (odd && d_signbit(x)) ? -(double)M_INF : (double)M_INF;
        }
        return (odd && d_signbit(x)) ? -0.0 : 0.0;
    }

    bool neg_res = false;

    if (x < 0.0) {
        if (M_FN(trunc)(y) != y) {
            raise_ex(MICROS_FE_INVALID);
            errno = EDOM;
            return (double)M_NAN;
        }
        neg_res = is_odd_integer(y);
        x = -x;
    }

    /* Fast exact path for small integer exponents that cannot prematurely overflow/underflow. */
    if (M_FN(trunc)(y) == y && M_FN(fabs)(y) <= 64.0) {
        int ex = 0;

        (void)M_FN(frexp)(x, &ex);
        int64_t est_exp = (int64_t)(ex >= 0 ? ex : -ex) * (int64_t)M_FN(fabs)(y);

        if (est_exp < 900) {
            int e = (int)M_FN(fabs)(y);
            double base = x;
            double acc = 1.0;

            while (e > 0) {
                if ((e & 1) != 0) acc *= base;
                e >>= 1;
                if (e > 0) base *= base;
            }
            if (y < 0.0) acc = 1.0 / acc;
            return neg_res ? -acc : acc;
        }
    }

    double p = y * M_FN(log)(x);

    if (d_isinf(p)) {
        if (p > 0.0) {
            raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
            errno = ERANGE;
            return neg_res ? -M_HUGE_VAL : M_HUGE_VAL;
        }
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return neg_res ? -0.0 : 0.0;
    }
    double res = M_FN(exp)(p);

    return neg_res ? -res : res;
}

float M_FN(powf)(float x, float y)
{
    if (y == 0.0f || x == 1.0f) return 1.0f;
    bool finite_nz = !f_isnan(x) && !f_isnan(y) && !f_isinf(x) && !f_isinf(y) && x != 0.0f;

    return narrow_f64_to_f32_erange(M_FN(pow)((double)x, (double)y), finite_nz);
}

/* ---------- Trigonometric & hyperbolic ---------- */

/* 3-part Cody-Waite PI/2 constants (sum accurate to > 120 bits, exact for |k| <= 2^20). */
static const double PIO2_1 = 1.57079632673412561417e+00;  /* 0x3ff921fb54400000 */
static const double PIO2_2 = 6.07710050630396597660e-11;  /* 0x3dd0b4611a600000 */
static const double PIO2_3 = 2.02226624879595063154e-21;  /* 0x3ba3198a2e037073 */
static const double INV_PIO2 = 6.36619772367581382433e-01;

static int trig_reduce(double x, double *r_out)
{
    double ax = M_FN(fabs)(x);

    if (ax > 1048576.0) {
        x = M_FN(fmod)(x, 6.28318530717958647693);
    }
    long long k = (long long)M_FN(round)(x * INV_PIO2);
    double fk = (double)k;
    double r = ((x - fk * PIO2_1) - fk * PIO2_2) - fk * PIO2_3;

    *r_out = r;
    return (int)(k & 3LL);
}

static double kernel_sin(double r)
{
    double r2 = r * r;
    double p = 1.0 / 355687428096000.0; /* 1/17! */

    p = -p * r2 + 1.0 / 1307674368000.0;  /* 1/15! */
    p = -p * r2 + 1.0 / 6227020800.0;     /* 1/13! */
    p = -p * r2 + 1.0 / 39916800.0;       /* 1/11! */
    p = -p * r2 + 1.0 / 362880.0;         /* 1/9! */
    p = -p * r2 + 1.0 / 5040.0;           /* 1/7! */
    p = -p * r2 + 1.0 / 120.0;            /* 1/5! */
    p = -p * r2 + 1.0 / 6.0;              /* 1/3! */
    return r - r * r2 * p;
}

static double kernel_cos(double r)
{
    double r2 = r * r;
    double p = 1.0 / 20922789888000.0; /* 1/16! */

    p = -p * r2 + 1.0 / 87178291200.0;  /* 1/14! */
    p = -p * r2 + 1.0 / 479001600.0;    /* 1/12! */
    p = -p * r2 + 1.0 / 3628800.0;      /* 1/10! */
    p = -p * r2 + 1.0 / 40320.0;        /* 1/8! */
    p = -p * r2 + 1.0 / 720.0;          /* 1/6! */
    p = -p * r2 + 1.0 / 24.0;           /* 1/4! */
    p = -p * r2 + 0.5;                  /* 1/2! */
    return 1.0 - r2 * p;
}

double M_FN(sin)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    if (d_isinf(x)) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    double r;
    int q = trig_reduce(x, &r);

    switch (q) {
    case 0: return kernel_sin(r);
    case 1: return kernel_cos(r);
    case 2: return -kernel_sin(r);
    default: return -kernel_cos(r);
    }
}

float M_FN(sinf)(float x) { return (float)M_FN(sin)((double)x); }

double M_FN(cos)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) return 1.0;
    if (d_isinf(x)) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    double r;
    int q = trig_reduce(x, &r);

    switch (q) {
    case 0: return kernel_cos(r);
    case 1: return -kernel_sin(r);
    case 2: return -kernel_cos(r);
    default: return kernel_sin(r);
    }
}

float M_FN(cosf)(float x) { return (float)M_FN(cos)((double)x); }

double M_FN(tan)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    if (d_isinf(x)) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    double r;
    int q = trig_reduce(x, &r);

    if ((q & 1) == 0) {
        return kernel_sin(r) / kernel_cos(r);
    }
    return -kernel_cos(r) / kernel_sin(r);
}

float M_FN(tanf)(float x) { return (float)M_FN(tan)((double)x); }

double M_FN(atan)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    bool neg = d_signbit(x);
    double ax = M_FN(fabs)(x);

    if (d_isinf(ax)) return neg ? -1.57079632679489661923 : 1.57079632679489661923;
    bool inv = false;
    bool mid = false;

    if (ax > 1.0) {
        ax = 1.0 / ax;
        inv = true;
    }
    if (ax > 0.26794919243112270647) { /* tan(pi/12) */
        const double SQRT3 = 1.73205080756887729353;

        ax = (ax * SQRT3 - 1.0) / (SQRT3 + ax);
        mid = true;
    }
    double t2 = ax * ax;
    double p = 1.0 / 25.0;

    p = -p * t2 + 1.0 / 23.0;
    p = -p * t2 + 1.0 / 21.0;
    p = -p * t2 + 1.0 / 19.0;
    p = -p * t2 + 1.0 / 17.0;
    p = -p * t2 + 1.0 / 15.0;
    p = -p * t2 + 1.0 / 13.0;
    p = -p * t2 + 1.0 / 11.0;
    p = -p * t2 + 1.0 / 9.0;
    p = -p * t2 + 1.0 / 7.0;
    p = -p * t2 + 1.0 / 5.0;
    p = -p * t2 + 1.0 / 3.0;
    double res = ax - ax * t2 * p;

    if (mid) res += 0.52359877559829887308; /* pi/6 */
    if (inv) res = 1.57079632679489661923 - res;
    return neg ? -res : res;
}

float M_FN(atanf)(float x) { return (float)M_FN(atan)((double)x); }

double M_FN(atan2)(double y, double x)
{
    const double PI = 3.14159265358979323846;
    const double PIO2 = 1.57079632679489661923;
    const double PIO4 = 0.78539816339744830962;

    if (d_isnan(x) || d_isnan(y)) return x + y;
    if (y == 0.0) {
        if (d_signbit(x)) return d_signbit(y) ? -PI : PI;
        return y;
    }
    if (x == 0.0) return d_signbit(y) ? -PIO2 : PIO2;
    if (d_isinf(y) && d_isinf(x)) {
        double a = d_signbit(x) ? (3.0 * PIO4) : PIO4;

        return d_signbit(y) ? -a : a;
    }
    if (d_isinf(y)) return d_signbit(y) ? -PIO2 : PIO2;
    if (d_isinf(x)) {
        if (d_signbit(x)) return d_signbit(y) ? -PI : PI;
        return d_signbit(y) ? -0.0 : 0.0;
    }
    double a = M_FN(atan)(y / x);

    if (x < 0.0) {
        return d_signbit(y) ? (a - PI) : (a + PI);
    }
    return a;
}

float M_FN(atan2f)(float y, float x) { return (float)M_FN(atan2)((double)y, (double)x); }

double M_FN(asin)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);

    if (ax > 1.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (ax <= 0.5) {
        return M_FN(atan2)(x, M_FN(sqrt)(1.0 - x * x));
    }
    double r = 1.57079632679489661923 - 2.0 * M_FN(atan2)(M_FN(sqrt)(0.5 * (1.0 - ax)), M_FN(sqrt)(0.5 * (1.0 + ax)));

    return d_signbit(x) ? -r : r;
}

float M_FN(asinf)(float x) { return (float)M_FN(asin)((double)x); }

double M_FN(acos)(double x)
{
    if (d_isnan(x)) return x;
    if (x < -1.0 || x > 1.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    return 2.0 * M_FN(atan2)(M_FN(sqrt)(1.0 - x), M_FN(sqrt)(1.0 + x));
}

float M_FN(acosf)(float x) { return (float)M_FN(acos)((double)x); }

double M_FN(sinh)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);
    double r;

    if (ax < 1.0) {
        double t = M_FN(expm1)(ax);

        r = 0.5 * (t + t / (1.0 + t));
    } else if (ax < 709.78) {
        double e = M_FN(exp)(ax);

        r = 0.5 * (e - 1.0 / e);
    } else {
        r = exp_scaled(ax, -1);
    }
    return d_signbit(x) ? -r : r;
}

float M_FN(sinhf)(float x)
{
    if (f_isnan(x) || f_isinf(x) || x == 0.0f) return x;
    return narrow_f64_to_f32_erange(M_FN(sinh)((double)x), true);
}

double M_FN(cosh)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) return 1.0;
    double ax = M_FN(fabs)(x);

    if (d_isinf(ax)) return ax;
    if (ax < 709.78) {
        double e = M_FN(exp)(ax);

        return 0.5 * (e + 1.0 / e);
    }
    return exp_scaled(ax, -1);
}

float M_FN(coshf)(float x)
{
    if (f_isnan(x)) return x;
    if (x == 0.0f) return 1.0f;
    if (f_isinf(x)) return M_INF;
    return narrow_f64_to_f32_erange(M_FN(cosh)((double)x), true);
}

double M_FN(tanh)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);

    if (ax >= 22.0) return d_signbit(x) ? -1.0 : 1.0;
    double t = M_FN(expm1)(2.0 * ax);
    double r = t / (t + 2.0);

    return d_signbit(x) ? -r : r;
}

float M_FN(tanhf)(float x) { return (float)M_FN(tanh)((double)x); }

double M_FN(asinh)(double x)
{
    if (d_isnan(x) || d_isinf(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);
    double r;

    if (ax > 1e8) {
        r = M_FN(log)(ax) + FULL_LN2;
    } else if (ax < 0.5) {
        r = M_FN(log1p)(ax + (ax * ax) / (1.0 + M_FN(sqrt)(1.0 + ax * ax)));
    } else {
        r = M_FN(log)(ax + M_FN(sqrt)(ax * ax + 1.0));
    }
    return d_signbit(x) ? -r : r;
}

float M_FN(asinhf)(float x) { return (float)M_FN(asinh)((double)x); }

double M_FN(acosh)(double x)
{
    if (d_isnan(x)) return x;
    if (x < 1.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (d_isinf(x)) return x;
    if (x == 1.0) return 0.0;
    if (x > 1e8) return M_FN(log)(x) + FULL_LN2;
    double t = x - 1.0;

    return M_FN(log1p)(t + M_FN(sqrt)(2.0 * t + t * t));
}

float M_FN(acoshf)(float x) { return (float)M_FN(acosh)((double)x); }

double M_FN(atanh)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);

    if (ax == 1.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return d_signbit(x) ? -(double)M_INF : (double)M_INF;
    }
    if (ax > 1.0) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    double r = 0.5 * M_FN(log1p)((2.0 * ax) / (1.0 - ax));

    return d_signbit(x) ? -r : r;
}

float M_FN(atanhf)(float x) { return (float)M_FN(atanh)((double)x); }

/* ---------- Error & Gamma functions ---------- */

static double erf_series(double ax)
{
    /* Positive-term Kummer series: erf(x) = (2/sqrt(pi)) * x * exp(-x^2) * sum (2x^2)^n / (2n+1)!! */
    const double TWO_OVER_SQRT_PI = 1.12837916709551257390;
    double x2 = ax * ax;
    double two_x2 = 2.0 * x2;
    double term = 1.0;
    double sum = 1.0;

    for (int n = 1; n <= 60; ++n) {
        term *= two_x2 / (double)(2 * n + 1);
        sum += term;
        if (term <= sum * 1e-17) {
            break;
        }
    }
    return TWO_OVER_SQRT_PI * ax * M_FN(exp)(-x2) * sum;
}

static double erfc_cf(double ax)
{
    /* Continued fraction for erfc(x) = exp(-x^2)/sqrt(pi) * (1/(x + (1/2)/(x + 1/(x + (3/2)/...)))) */
    const double INV_SQRT_PI = 0.56418958354775628695;
    int steps = ax < 2.5 ? 96 : 48;
    double cf = ax;

    for (int k = steps; k >= 1; --k) {
        cf = ax + (0.5 * (double)k) / cf;
    }
    return (INV_SQRT_PI * M_FN(exp)(-ax * ax)) / cf;
}

double M_FN(erf)(double x)
{
    if (d_isnan(x) || x == 0.0) return x;
    double ax = M_FN(fabs)(x);
    double r;

    if (d_isinf(ax) || ax >= 6.0) {
        r = 1.0;
    } else if (ax < 2.5) {
        r = erf_series(ax);
    } else {
        r = 1.0 - erfc_cf(ax);
    }
    return d_signbit(x) ? -r : r;
}

float M_FN(erff)(float x) { return (float)M_FN(erf)((double)x); }

double M_FN(erfc)(double x)
{
    if (d_isnan(x)) return x;
    if (x == 0.0) return 1.0;
    if (d_isinf(x)) return d_signbit(x) ? 2.0 : 0.0;
    if (x < 0.0) {
        if (x < -6.0) return 2.0;
        return 2.0 - M_FN(erfc)(-x);
    }
    if (x < 1.25) return 1.0 - erf_series(x);
    if (x >= 27.5) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return 0.0;
    }
    double r = erfc_cf(x);

    if (r == 0.0 || (d2u(r) & UINT64_C(0x7ff0000000000000)) == 0) {
        raise_ex(MICROS_FE_UNDERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
    }
    return r;
}

float M_FN(erfcf)(float x)
{
    if (f_isnan(x)) return x;
    if (x == 0.0f) return 1.0f;
    if (f_isinf(x)) return f_signbit(x) ? 2.0f : 0.0f;
    return narrow_f64_to_f32_erange(M_FN(erfc)((double)x), true);
}

/* Lanczos approximation (g=7, N=9) for Gamma / lgamma */
static double lanczos_sum(double z)
{
    static const double coeffs[9] = {
        0.99999999999980993227684700473478,
        676.520368121885098567009190444019,
        -1259.13921672240287047156078755283,
        771.3234287776530788486528258894,
        -176.61502916214059906584551354,
        12.507343278686904814458936853,
        -0.13857109526572011689554707,
        9.984369578019570859563e-6,
        1.50563273514931155834e-7,
    };
    double s = coeffs[0];

    for (int i = 1; i < 9; ++i) {
        s += coeffs[i] / (z + (double)i);
    }
    return s;
}

static double sin_pi_reduced(double x, int *sign_out)
{
    const double PI = 3.14159265358979323846;
    double n = M_FN(round)(x);
    double r = x - n; /* |r| <= 0.5: zero cancellation near 0 and all integers */
    int64_t ni = (int64_t)n;
    double s = M_FN(sin)(PI * r);
    double signed_s = ((ni & 1) != 0) ? -s : s;

    *sign_out = (signed_s < 0.0) ? -1 : 1;
    return M_FN(fabs)(s);
}

static double lgamma_core(double x, int *sg_out)
{
    const double HALF_LN_2PI = 0.91893853320467274178;
    const double PI = 3.14159265358979323846;

    *sg_out = 1;
    if (d_isnan(x)) return x;
    if (d_isinf(x)) return (double)M_INF;
    if (x <= 0.0 && M_FN(trunc)(x) == x) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return (double)M_INF;
    }
    if (x < 0.5) {
        int sg = 1;
        int dummy = 1;
        double abs_s = sin_pi_reduced(x, &sg);
        double r = M_FN(log)(PI / abs_s) - lgamma_core(1.0 - x, &dummy);

        *sg_out = sg;
        if (d_isinf(r)) {
            raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
            errno = ERANGE;
        }
        return r;
    }
    if (x == 1.0 || x == 2.0) return 0.0;
    if (x > 2.556348e305) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return M_HUGE_VAL;
    }
    double z = x - 1.0;
    double t = z + 7.5;

    return HALF_LN_2PI + (z + 0.5) * M_FN(log)(t) - t + M_FN(log)(lanczos_sum(z));
}

double M_FN(lgamma)(double x)
{
    int sg = 1;
    double r = lgamma_core(x, &sg);

    M_SIGNGAM = sg;
    return r;
}

float M_FN(lgammaf)(float x)
{
    if (f_isnan(x)) return x;
    if (f_isinf(x)) return M_INF;
    return narrow_f64_to_f32_erange(M_FN(lgamma)((double)x), true);
}

double M_FN(tgamma)(double x)
{
    const double PI = 3.14159265358979323846;

    if (d_isnan(x)) return x;
    if (x == 0.0) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return d_signbit(x) ? -(double)M_INF : (double)M_INF;
    }
    if (d_isinf(x)) {
        if (x < 0.0) {
            raise_ex(MICROS_FE_INVALID);
            errno = EDOM;
            return (double)M_NAN;
        }
        return x;
    }
    if (x < 0.0 && M_FN(trunc)(x) == x) {
        raise_ex(MICROS_FE_INVALID);
        errno = EDOM;
        return (double)M_NAN;
    }
    if (x > 0.0 && x <= 23.0 && M_FN(trunc)(x) == x) {
        double acc = 1.0;
        int n = (int)x;

        for (int i = 2; i < n; ++i) {
            acc *= (double)i;
        }
        return acc;
    }
    if (x > 171.62437695630272) {
        raise_ex(MICROS_FE_OVERFLOW | MICROS_FE_INEXACT);
        errno = ERANGE;
        return M_HUGE_VAL;
    }
    if (x < 0.5) {
        int sg = 1;
        double abs_s = sin_pi_reduced(x, &sg);

        if (x < -170.0) {
            int dummy = 1;
            double log_mag = M_FN(log)(PI / abs_s) - lgamma_core(1.0 - x, &dummy);
            double mag = M_FN(exp)(log_mag);

            return sg < 0 ? -mag : mag;
        }
        double denom = abs_s * M_FN(tgamma)(1.0 - x);
        struct micros_fenv_state *env = math_fenv();
        struct micros_fenv_state local = {.round = env->round, .excepts = 0};
        uint64_t rbits = micros_sfp_f64_div(d2u(PI), d2u(denom), &local);

        env->excepts |= local.excepts;
        if ((local.excepts & (MICROS_FE_OVERFLOW | MICROS_FE_UNDERFLOW)) != 0) {
            errno = ERANGE;
        }
        double mag = u2d(rbits);

        return sg < 0 ? -mag : mag;
    }
    int dummy = 1;
    double lg = lgamma_core(x, &dummy);

    return M_FN(exp)(lg);
}

float M_FN(tgammaf)(float x)
{
    if (f_isnan(x)) return x;
    if (x == 0.0f) {
        raise_ex(MICROS_FE_DIVBYZERO);
        errno = ERANGE;
        return f_signbit(x) ? -M_INF : M_INF;
    }
    if (f_isinf(x)) {
        if (x < 0.0f) {
            raise_ex(MICROS_FE_INVALID);
            errno = EDOM;
            return M_NAN;
        }
        return x;
    }
    return narrow_f64_to_f32_erange(M_FN(tgamma)((double)x), true);
}

#ifndef MICROS_HOST_MATH_TEST
/* Long-double (*l) wrappers backed by the IEEE-754 binary64 core (ADR-0190). */
long double fabsl(long double x) { return (long double)fabs((double)x); }
long double copysignl(long double x, long double y) { return (long double)copysign((double)x, (double)y); }
long double nextafterl(long double x, long double y) { return (long double)nextafter((double)x, (double)y); }
long double nexttowardl(long double x, long double y) { return (long double)nexttoward((double)x, y); }
long double nanl(const char *tagp) { return (long double)nan(tagp); }
long double frexpl(long double value, int *exp) { return (long double)frexp((double)value, exp); }
long double ldexpl(long double x, int exp) { return (long double)ldexp((double)x, exp); }
long double scalbnl(long double x, int n) { return (long double)scalbn((double)x, n); }
long double scalblnl(long double x, long n) { return (long double)scalbln((double)x, n); }
int ilogbl(long double x) { return ilogb((double)x); }
long double logbl(long double x) { return (long double)logb((double)x); }
long double modfl(long double x, long double *iptr)
{
    double di = 0.0;
    double r = modf((double)x, &di);

    if (iptr != NULL) *iptr = (long double)di;
    return (long double)r;
}
long double ceill(long double x) { return (long double)ceil((double)x); }
long double floorl(long double x) { return (long double)floor((double)x); }
long double truncl(long double x) { return (long double)trunc((double)x); }
long double roundl(long double x) { return (long double)round((double)x); }
long lroundl(long double x) { return lround((double)x); }
long long llroundl(long double x) { return llround((double)x); }
long double rintl(long double x) { return (long double)rint((double)x); }
long lrintl(long double x) { return lrint((double)x); }
long long llrintl(long double x) { return llrint((double)x); }
long double nearbyintl(long double x) { return (long double)nearbyint((double)x); }
long double fmodl(long double x, long double y) { return (long double)fmod((double)x, (double)y); }
long double remainderl(long double x, long double y) { return (long double)remainder((double)x, (double)y); }
long double remquol(long double x, long double y, int *quo) { return (long double)remquo((double)x, (double)y, quo); }
long double fminl(long double x, long double y) { return (long double)fmin((double)x, (double)y); }
long double fmaxl(long double x, long double y) { return (long double)fmax((double)x, (double)y); }
long double fdiml(long double x, long double y) { return (long double)fdim((double)x, (double)y); }
long double fmal(long double x, long double y, long double z) { return (long double)fma((double)x, (double)y, (double)z); }
long double sqrtl(long double x) { return (long double)sqrt((double)x); }
long double cbrtl(long double x) { return (long double)cbrt((double)x); }
long double hypotl(long double x, long double y) { return (long double)hypot((double)x, (double)y); }
long double powl(long double x, long double y) { return (long double)pow((double)x, (double)y); }
long double expl(long double x) { return (long double)exp((double)x); }
long double exp2l(long double x) { return (long double)exp2((double)x); }
long double expm1l(long double x) { return (long double)expm1((double)x); }
long double logl(long double x) { return (long double)log((double)x); }
long double log2l(long double x) { return (long double)log2((double)x); }
long double log10l(long double x) { return (long double)log10((double)x); }
long double log1pl(long double x) { return (long double)log1p((double)x); }
long double sinl(long double x) { return (long double)sin((double)x); }
long double cosl(long double x) { return (long double)cos((double)x); }
long double tanl(long double x) { return (long double)tan((double)x); }
long double asinl(long double x) { return (long double)asin((double)x); }
long double acosl(long double x) { return (long double)acos((double)x); }
long double atanl(long double x) { return (long double)atan((double)x); }
long double atan2l(long double y, long double x) { return (long double)atan2((double)y, (double)x); }
long double sinhl(long double x) { return (long double)sinh((double)x); }
long double coshl(long double x) { return (long double)cosh((double)x); }
long double tanhl(long double x) { return (long double)tanh((double)x); }
long double asinhl(long double x) { return (long double)asinh((double)x); }
long double acoshl(long double x) { return (long double)acosh((double)x); }
long double atanhl(long double x) { return (long double)atanh((double)x); }
long double erfl(long double x) { return (long double)erf((double)x); }
long double erfcl(long double x) { return (long double)erfc((double)x); }
long double lgammal(long double x) { return (long double)lgamma((double)x); }
long double tgammal(long double x) { return (long double)tgamma((double)x); }
#endif
