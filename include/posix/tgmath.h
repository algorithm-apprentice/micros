#ifndef _MICROS_POSIX_TGMATH_H
#define _MICROS_POSIX_TGMATH_H

#include <math.h>

/*
 * ISO C17 7.25 real type-generic math dispatch (integers promote to double;
 * long double dominates double which dominates float).
 */
#define __MICROS_TG_PROMOTE(x) \
    _Generic((x), long double: (long double)0, float: (float)0, default: (double)0)

#define __MICROS_TG_1(fn, x) \
    _Generic(__MICROS_TG_PROMOTE(x), long double: fn##l, float: fn##f, default: fn)(x)

#define __MICROS_TG_2(fn, x, y) \
    _Generic( \
        __MICROS_TG_PROMOTE(x) + __MICROS_TG_PROMOTE(y), \
        long double: fn##l, \
        float: fn##f, \
        default: fn \
    )(x, y)

#define __MICROS_TG_3(fn, x, y, z) \
    _Generic( \
        __MICROS_TG_PROMOTE(x) + __MICROS_TG_PROMOTE(y) + __MICROS_TG_PROMOTE(z), \
        long double: fn##l, \
        float: fn##f, \
        default: fn \
    )(x, y, z)

#define __MICROS_TG_1A(fn, x, a) \
    _Generic(__MICROS_TG_PROMOTE(x), long double: fn##l, float: fn##f, default: fn)(x, a)

#define __MICROS_TG_2A(fn, x, y, a) \
    _Generic( \
        __MICROS_TG_PROMOTE(x) + __MICROS_TG_PROMOTE(y), \
        long double: fn##l, \
        float: fn##f, \
        default: fn \
    )(x, y, a)

#define acos(x) __MICROS_TG_1(acos, x)
#define asin(x) __MICROS_TG_1(asin, x)
#define atan(x) __MICROS_TG_1(atan, x)
#define acosh(x) __MICROS_TG_1(acosh, x)
#define asinh(x) __MICROS_TG_1(asinh, x)
#define atanh(x) __MICROS_TG_1(atanh, x)
#define cos(x) __MICROS_TG_1(cos, x)
#define sin(x) __MICROS_TG_1(sin, x)
#define tan(x) __MICROS_TG_1(tan, x)
#define cosh(x) __MICROS_TG_1(cosh, x)
#define sinh(x) __MICROS_TG_1(sinh, x)
#define tanh(x) __MICROS_TG_1(tanh, x)
#define exp(x) __MICROS_TG_1(exp, x)
#define exp2(x) __MICROS_TG_1(exp2, x)
#define expm1(x) __MICROS_TG_1(expm1, x)
#define log(x) __MICROS_TG_1(log, x)
#define log10(x) __MICROS_TG_1(log10, x)
#define log1p(x) __MICROS_TG_1(log1p, x)
#define log2(x) __MICROS_TG_1(log2, x)
#define logb(x) __MICROS_TG_1(logb, x)
#define cbrt(x) __MICROS_TG_1(cbrt, x)
#define fabs(x) __MICROS_TG_1(fabs, x)
#define sqrt(x) __MICROS_TG_1(sqrt, x)
#define erf(x) __MICROS_TG_1(erf, x)
#define erfc(x) __MICROS_TG_1(erfc, x)
#define lgamma(x) __MICROS_TG_1(lgamma, x)
#define tgamma(x) __MICROS_TG_1(tgamma, x)
#define ceil(x) __MICROS_TG_1(ceil, x)
#define floor(x) __MICROS_TG_1(floor, x)
#define nearbyint(x) __MICROS_TG_1(nearbyint, x)
#define rint(x) __MICROS_TG_1(rint, x)
#define lrint(x) __MICROS_TG_1(lrint, x)
#define llrint(x) __MICROS_TG_1(llrint, x)
#define round(x) __MICROS_TG_1(round, x)
#define lround(x) __MICROS_TG_1(lround, x)
#define llround(x) __MICROS_TG_1(llround, x)
#define trunc(x) __MICROS_TG_1(trunc, x)
#define ilogb(x) __MICROS_TG_1(ilogb, x)

#define atan2(y, x) __MICROS_TG_2(atan2, y, x)
#define copysign(x, y) __MICROS_TG_2(copysign, x, y)
#define fdim(x, y) __MICROS_TG_2(fdim, x, y)
#define fmax(x, y) __MICROS_TG_2(fmax, x, y)
#define fmin(x, y) __MICROS_TG_2(fmin, x, y)
#define fmod(x, y) __MICROS_TG_2(fmod, x, y)
#define hypot(x, y) __MICROS_TG_2(hypot, x, y)
#define nextafter(x, y) __MICROS_TG_2(nextafter, x, y)
#define pow(x, y) __MICROS_TG_2(pow, x, y)
#define remainder(x, y) __MICROS_TG_2(remainder, x, y)

#define frexp(x, exp_p) __MICROS_TG_1A(frexp, x, exp_p)
#define ldexp(x, exp_v) __MICROS_TG_1A(ldexp, x, exp_v)
#define nexttoward(x, y) __MICROS_TG_1A(nexttoward, x, y)
#define scalbn(x, n) __MICROS_TG_1A(scalbn, x, n)
#define scalbln(x, n) __MICROS_TG_1A(scalbln, x, n)

#define fma(x, y, z) __MICROS_TG_3(fma, x, y, z)
#define remquo(x, y, quo_p) __MICROS_TG_2A(remquo, x, y, quo_p)

#endif
