#ifndef _MICROS_POSIX_MATH_H
#define _MICROS_POSIX_MATH_H

typedef float float_t;
typedef double double_t;

#define HUGE_VAL (__builtin_huge_val())
#define HUGE_VALF (__builtin_huge_valf())
#define HUGE_VALL (__builtin_huge_vall())
#define INFINITY (__builtin_inff())
#define NAN (__builtin_nanf(""))

#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4

#define FP_ILOGB0 (-2147483647 - 1)
#define FP_ILOGBNAN (-2147483647 - 1)

#define MATH_ERRNO 1
#define MATH_ERREXCEPT 2
#define math_errhandling (MATH_ERRNO | MATH_ERREXCEPT)

#define M_E 2.71828182845904523536
#define M_LOG2E 1.44269504088896340736
#define M_LOG10E 0.43429448190325182765
#define M_LN2 0.69314718055994530942
#define M_LN10 2.30258509299404568402
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
#define M_PI_4 0.78539816339744830962
#define M_1_PI 0.31830988618379067154
#define M_2_PI 0.63661977236758134308
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2 1.41421356237309504880
#define M_SQRT1_2 0.70710678118654752440

extern int signgam;

int __micros_fpclassifyf(float x);
int __micros_fpclassifyd(double x);
int __micros_signbitf(float x);
int __micros_signbitd(double x);

#define fpclassify(x) \
    _Generic((x), float: __micros_fpclassifyf, default: __micros_fpclassifyd)(x)
#define isfinite(x) (fpclassify(x) > FP_INFINITE)
#define isinf(x) (fpclassify(x) == FP_INFINITE)
#define isnan(x) (fpclassify(x) == FP_NAN)
#define isnormal(x) (fpclassify(x) == FP_NORMAL)
#define signbit(x) \
    _Generic((x), float: __micros_signbitf, default: __micros_signbitd)(x)

static inline int __micros_isunorderedf(float x, float y)
{
    return __micros_fpclassifyf(x) == FP_NAN || __micros_fpclassifyf(y) == FP_NAN;
}

static inline int __micros_isunorderedd(double x, double y)
{
    return __micros_fpclassifyd(x) == FP_NAN || __micros_fpclassifyd(y) == FP_NAN;
}

static inline int __micros_isgreaterf(float x, float y)
{
    return !__micros_isunorderedf(x, y) && x > y;
}

static inline int __micros_isgreaterd(double x, double y)
{
    return !__micros_isunorderedd(x, y) && x > y;
}

static inline int __micros_isgreaterequalf(float x, float y)
{
    return !__micros_isunorderedf(x, y) && x >= y;
}

static inline int __micros_isgreaterequald(double x, double y)
{
    return !__micros_isunorderedd(x, y) && x >= y;
}

static inline int __micros_islessf(float x, float y)
{
    return !__micros_isunorderedf(x, y) && x < y;
}

static inline int __micros_islessd(double x, double y)
{
    return !__micros_isunorderedd(x, y) && x < y;
}

static inline int __micros_islessequalf(float x, float y)
{
    return !__micros_isunorderedf(x, y) && x <= y;
}

static inline int __micros_islessequald(double x, double y)
{
    return !__micros_isunorderedd(x, y) && x <= y;
}

static inline int __micros_islessgreaterf(float x, float y)
{
    return !__micros_isunorderedf(x, y) && (x < y || x > y);
}

static inline int __micros_islessgreaterd(double x, double y)
{
    return !__micros_isunorderedd(x, y) && (x < y || x > y);
}

#define isunordered(x, y) \
    _Generic((x) + (y), float: __micros_isunorderedf, default: __micros_isunorderedd)((x), (y))
#define isgreater(x, y) \
    _Generic((x) + (y), float: __micros_isgreaterf, default: __micros_isgreaterd)((x), (y))
#define isgreaterequal(x, y) \
    _Generic((x) + (y), float: __micros_isgreaterequalf, default: __micros_isgreaterequald)((x), (y))
#define isless(x, y) \
    _Generic((x) + (y), float: __micros_islessf, default: __micros_islessd)((x), (y))
#define islessequal(x, y) \
    _Generic((x) + (y), float: __micros_islessequalf, default: __micros_islessequald)((x), (y))
#define islessgreater(x, y) \
    _Generic((x) + (y), float: __micros_islessgreaterf, default: __micros_islessgreaterd)((x), (y))

/* Classification & manipulation */
double fabs(double x);
float fabsf(float x);
long double fabsl(long double x);
double copysign(double x, double y);
float copysignf(float x, float y);
long double copysignl(long double x, long double y);
double nextafter(double x, double y);
float nextafterf(float x, float y);
long double nextafterl(long double x, long double y);
double nexttoward(double x, long double y);
float nexttowardf(float x, long double y);
long double nexttowardl(long double x, long double y);
double nan(const char *tagp);
float nanf(const char *tagp);
long double nanl(const char *tagp);
double frexp(double value, int *exp);
float frexpf(float value, int *exp);
long double frexpl(long double value, int *exp);
double ldexp(double x, int exp);
float ldexpf(float x, int exp);
long double ldexpl(long double x, int exp);
double scalbn(double x, int n);
float scalbnf(float x, int n);
long double scalbnl(long double x, int n);
double scalbln(double x, long n);
float scalblnf(float x, long n);
long double scalblnl(long double x, long n);
int ilogb(double x);
int ilogbf(float x);
int ilogbl(long double x);
double logb(double x);
float logbf(float x);
long double logbl(long double x);
double modf(double x, double *iptr);
float modff(float x, float *iptr);
long double modfl(long double x, long double *iptr);

/* Rounding, remainder, min/max, fma */
double ceil(double x);
float ceilf(float x);
long double ceill(long double x);
double floor(double x);
float floorf(float x);
long double floorl(long double x);
double trunc(double x);
float truncf(float x);
long double truncl(long double x);
double round(double x);
float roundf(float x);
long double roundl(long double x);
long lround(double x);
long lroundf(float x);
long lroundl(long double x);
long long llround(double x);
long long llroundf(float x);
long long llroundl(long double x);
double rint(double x);
float rintf(float x);
long double rintl(long double x);
long lrint(double x);
long lrintf(float x);
long lrintl(long double x);
long long llrint(double x);
long long llrintf(float x);
long long llrintl(long double x);
double nearbyint(double x);
float nearbyintf(float x);
long double nearbyintl(long double x);
double fmod(double x, double y);
float fmodf(float x, float y);
long double fmodl(long double x, long double y);
double remainder(double x, double y);
float remainderf(float x, float y);
long double remainderl(long double x, long double y);
double remquo(double x, double y, int *quo);
float remquof(float x, float y, int *quo);
long double remquol(long double x, long double y, int *quo);
double fmin(double x, double y);
float fminf(float x, float y);
long double fminl(long double x, long double y);
double fmax(double x, double y);
float fmaxf(float x, float y);
long double fmaxl(long double x, long double y);
double fdim(double x, double y);
float fdimf(float x, float y);
long double fdiml(long double x, long double y);
double fma(double x, double y, double z);
float fmaf(float x, float y, float z);
long double fmal(long double x, long double y, long double z);

/* Roots, powers, exponential & logarithmic */
double sqrt(double x);
float sqrtf(float x);
long double sqrtl(long double x);
double cbrt(double x);
float cbrtf(float x);
long double cbrtl(long double x);
double hypot(double x, double y);
float hypotf(float x, float y);
long double hypotl(long double x, long double y);
double pow(double x, double y);
float powf(float x, float y);
long double powl(long double x, long double y);
double exp(double x);
float expf(float x);
long double expl(long double x);
double exp2(double x);
float exp2f(float x);
long double exp2l(long double x);
double expm1(double x);
float expm1f(float x);
long double expm1l(long double x);
double log(double x);
float logf(float x);
long double logl(long double x);
double log2(double x);
float log2f(float x);
long double log2l(long double x);
double log10(double x);
float log10f(float x);
long double log10l(long double x);
double log1p(double x);
float log1pf(float x);
long double log1pl(long double x);

/* Trigonometric & hyperbolic */
double sin(double x);
float sinf(float x);
long double sinl(long double x);
double cos(double x);
float cosf(float x);
long double cosl(long double x);
double tan(double x);
float tanf(float x);
long double tanl(long double x);
double asin(double x);
float asinf(float x);
long double asinl(long double x);
double acos(double x);
float acosf(float x);
long double acosl(long double x);
double atan(double x);
float atanf(float x);
long double atanl(long double x);
double atan2(double y, double x);
float atan2f(float y, float x);
long double atan2l(long double y, long double x);
double sinh(double x);
float sinhf(float x);
long double sinhl(long double x);
double cosh(double x);
float coshf(float x);
long double coshl(long double x);
double tanh(double x);
float tanhf(float x);
long double tanhl(long double x);
double asinh(double x);
float asinhf(float x);
long double asinhl(long double x);
double acosh(double x);
float acoshf(float x);
long double acoshl(long double x);
double atanh(double x);
float atanhf(float x);
long double atanhl(long double x);

/* Error and gamma functions */
double erf(double x);
float erff(float x);
long double erfl(long double x);
double erfc(double x);
float erfcf(float x);
long double erfcl(long double x);
double lgamma(double x);
float lgammaf(float x);
long double lgammal(long double x);
double tgamma(double x);
float tgammaf(float x);
long double tgammal(long double x);

/* XSI Bessel functions */
double j0(double x);
double j1(double x);
double jn(int n, double x);
double y0(double x);
double y1(double x);
double yn(int n, double x);

#endif
