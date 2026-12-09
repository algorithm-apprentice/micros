#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_softfp_core.h"

#include <stdint.h>
#include <string.h>

static uint64_t dbl_to_u64(double d)
{
    uint64_t u;

    memcpy(&u, &d, sizeof(u));
    return u;
}

static double u64_to_dbl(uint64_t u)
{
    double d;

    memcpy(&d, &u, sizeof(d));
    return d;
}

static uint32_t flt_to_u32(float f)
{
    uint32_t u;

    memcpy(&u, &f, sizeof(u));
    return u;
}

static float u32_to_flt(uint32_t u)
{
    float f;

    memcpy(&f, &u, sizeof(f));
    return f;
}

/* ---- Binary64 (double) GCC/LLVM soft-fp ABI ---- */

double __adddf3(double a, double b);
double __subdf3(double a, double b);
double __muldf3(double a, double b);
double __divdf3(double a, double b);
double __negdf2(double a);
int __eqdf2(double a, double b);
int __nedf2(double a, double b);
int __ltdf2(double a, double b);
int __ledf2(double a, double b);
int __gtdf2(double a, double b);
int __gedf2(double a, double b);
int __unorddf2(double a, double b);
int32_t __fixdfsi(double a);
int64_t __fixdfdi(double a);
uint32_t __fixunsdfsi(double a);
uint64_t __fixunsdfdi(double a);
double __floatsidf(int32_t v);
double __floatdidf(int64_t v);
double __floatunsidf(uint32_t v);
double __floatundidf(uint64_t v);

double __adddf3(double a, double b)
{
    return u64_to_dbl(micros_sfp_f64_add(dbl_to_u64(a), dbl_to_u64(b), micros_posix_fenv_current()));
}

double __subdf3(double a, double b)
{
    return u64_to_dbl(micros_sfp_f64_sub(dbl_to_u64(a), dbl_to_u64(b), micros_posix_fenv_current()));
}

double __muldf3(double a, double b)
{
    return u64_to_dbl(micros_sfp_f64_mul(dbl_to_u64(a), dbl_to_u64(b), micros_posix_fenv_current()));
}

double __divdf3(double a, double b)
{
    return u64_to_dbl(micros_sfp_f64_div(dbl_to_u64(a), dbl_to_u64(b), micros_posix_fenv_current()));
}

double __negdf2(double a)
{
    return u64_to_dbl(dbl_to_u64(a) ^ UINT64_C(0x8000000000000000));
}

int __eqdf2(double a, double b)
{
    int c = micros_sfp_f64_cmp(dbl_to_u64(a), dbl_to_u64(b), false, micros_posix_fenv_current());

    return c == 0 ? 0 : 1;
}

int __nedf2(double a, double b)
{
    return __eqdf2(a, b);
}

int __ltdf2(double a, double b)
{
    int c = micros_sfp_f64_cmp(dbl_to_u64(a), dbl_to_u64(b), true, micros_posix_fenv_current());

    return c == 2 ? 1 : c;
}

int __ledf2(double a, double b)
{
    int c = micros_sfp_f64_cmp(dbl_to_u64(a), dbl_to_u64(b), true, micros_posix_fenv_current());

    return c == 2 ? 1 : c;
}

int __gtdf2(double a, double b)
{
    int c = micros_sfp_f64_cmp(dbl_to_u64(a), dbl_to_u64(b), true, micros_posix_fenv_current());

    return c == 2 ? -1 : c;
}

int __gedf2(double a, double b)
{
    int c = micros_sfp_f64_cmp(dbl_to_u64(a), dbl_to_u64(b), true, micros_posix_fenv_current());

    return c == 2 ? -1 : c;
}

int __unorddf2(double a, double b)
{
    return micros_sfp_f64_unord(dbl_to_u64(a), dbl_to_u64(b), micros_posix_fenv_current()) ? 1 : 0;
}

int32_t __fixdfsi(double a)
{
    return micros_sfp_f64_to_i32(dbl_to_u64(a), micros_posix_fenv_current());
}

int64_t __fixdfdi(double a)
{
    return micros_sfp_f64_to_i64(dbl_to_u64(a), micros_posix_fenv_current());
}

uint32_t __fixunsdfsi(double a)
{
    return micros_sfp_f64_to_u32(dbl_to_u64(a), micros_posix_fenv_current());
}

uint64_t __fixunsdfdi(double a)
{
    return micros_sfp_f64_to_u64(dbl_to_u64(a), micros_posix_fenv_current());
}

double __floatsidf(int32_t v)
{
    return u64_to_dbl(micros_sfp_i32_to_f64(v, micros_posix_fenv_current()));
}

double __floatdidf(int64_t v)
{
    return u64_to_dbl(micros_sfp_i64_to_f64(v, micros_posix_fenv_current()));
}

double __floatunsidf(uint32_t v)
{
    return u64_to_dbl(micros_sfp_u32_to_f64(v, micros_posix_fenv_current()));
}

double __floatundidf(uint64_t v)
{
    return u64_to_dbl(micros_sfp_u64_to_f64(v, micros_posix_fenv_current()));
}

/* ---- Binary32 (float) GCC/LLVM soft-fp ABI ---- */

float __addsf3(float a, float b);
float __subsf3(float a, float b);
float __mulsf3(float a, float b);
float __divsf3(float a, float b);
float __negsf2(float a);
int __eqsf2(float a, float b);
int __nesf2(float a, float b);
int __ltsf2(float a, float b);
int __lesf2(float a, float b);
int __gtsf2(float a, float b);
int __gesf2(float a, float b);
int __unordsf2(float a, float b);
int32_t __fixsfsi(float a);
int64_t __fixsfdi(float a);
uint32_t __fixunssfsi(float a);
uint64_t __fixunssfdi(float a);
float __floatsisf(int32_t v);
float __floatdisf(int64_t v);
float __floatunsisf(uint32_t v);
float __floatundisf(uint64_t v);
double __extendsfdf2(float a);
float __truncdfsf2(double a);

float __addsf3(float a, float b)
{
    return u32_to_flt(micros_sfp_f32_add(flt_to_u32(a), flt_to_u32(b), micros_posix_fenv_current()));
}

float __subsf3(float a, float b)
{
    return u32_to_flt(micros_sfp_f32_sub(flt_to_u32(a), flt_to_u32(b), micros_posix_fenv_current()));
}

float __mulsf3(float a, float b)
{
    return u32_to_flt(micros_sfp_f32_mul(flt_to_u32(a), flt_to_u32(b), micros_posix_fenv_current()));
}

float __divsf3(float a, float b)
{
    return u32_to_flt(micros_sfp_f32_div(flt_to_u32(a), flt_to_u32(b), micros_posix_fenv_current()));
}

float __negsf2(float a)
{
    return u32_to_flt(flt_to_u32(a) ^ UINT32_C(0x80000000));
}

int __eqsf2(float a, float b)
{
    int c = micros_sfp_f32_cmp(flt_to_u32(a), flt_to_u32(b), false, micros_posix_fenv_current());

    return c == 0 ? 0 : 1;
}

int __nesf2(float a, float b)
{
    return __eqsf2(a, b);
}

int __ltsf2(float a, float b)
{
    int c = micros_sfp_f32_cmp(flt_to_u32(a), flt_to_u32(b), true, micros_posix_fenv_current());

    return c == 2 ? 1 : c;
}

int __lesf2(float a, float b)
{
    int c = micros_sfp_f32_cmp(flt_to_u32(a), flt_to_u32(b), true, micros_posix_fenv_current());

    return c == 2 ? 1 : c;
}

int __gtsf2(float a, float b)
{
    int c = micros_sfp_f32_cmp(flt_to_u32(a), flt_to_u32(b), true, micros_posix_fenv_current());

    return c == 2 ? -1 : c;
}

int __gesf2(float a, float b)
{
    int c = micros_sfp_f32_cmp(flt_to_u32(a), flt_to_u32(b), true, micros_posix_fenv_current());

    return c == 2 ? -1 : c;
}

int __unordsf2(float a, float b)
{
    return micros_sfp_f32_unord(flt_to_u32(a), flt_to_u32(b), micros_posix_fenv_current()) ? 1 : 0;
}

int32_t __fixsfsi(float a)
{
    return micros_sfp_f32_to_i32(flt_to_u32(a), micros_posix_fenv_current());
}

int64_t __fixsfdi(float a)
{
    return micros_sfp_f32_to_i64(flt_to_u32(a), micros_posix_fenv_current());
}

uint32_t __fixunssfsi(float a)
{
    return micros_sfp_f32_to_u32(flt_to_u32(a), micros_posix_fenv_current());
}

uint64_t __fixunssfdi(float a)
{
    return micros_sfp_f32_to_u64(flt_to_u32(a), micros_posix_fenv_current());
}

float __floatsisf(int32_t v)
{
    return u32_to_flt(micros_sfp_i32_to_f32(v, micros_posix_fenv_current()));
}

float __floatdisf(int64_t v)
{
    return u32_to_flt(micros_sfp_i64_to_f32(v, micros_posix_fenv_current()));
}

float __floatunsisf(uint32_t v)
{
    return u32_to_flt(micros_sfp_u32_to_f32(v, micros_posix_fenv_current()));
}

float __floatundisf(uint64_t v)
{
    return u32_to_flt(micros_sfp_u64_to_f32(v, micros_posix_fenv_current()));
}

double __extendsfdf2(float a)
{
    return u64_to_dbl(micros_sfp_f32_to_f64(flt_to_u32(a), micros_posix_fenv_current()));
}

float __truncdfsf2(double a)
{
    return u32_to_flt(micros_sfp_f64_to_f32(dbl_to_u64(a), micros_posix_fenv_current()));
}

/* ---- Binary128 (long double on RV64 lp64) bridge via binary64 ---- */

struct f128_bits {
    uint64_t lo;
    uint64_t hi;
};

static long double f64_bits_to_ld(uint64_t u, struct micros_fenv_state *env)
{
    struct f128_bits q = {0, 0};
    uint64_t sign = u >> 63;
    int exp = (int)((u >> 52) & 0x7ffU);
    uint64_t frac = u & UINT64_C(0x000fffffffffffff);
    long double out;

    if (exp == 0x7ff) {
        if (frac != 0) {
            if ((frac & (UINT64_C(1) << 51)) == 0 && env != NULL) {
                env->excepts |= MICROS_FE_INVALID;
            }
            frac |= (UINT64_C(1) << 51);
        }
        q.hi = (sign << 63) | UINT64_C(0x7fff000000000000) | (frac >> 4);
        q.lo = frac << 60;
    } else if (exp == 0) {
        if (frac == 0) {
            q.hi = sign << 63;
        } else {
            int lz = 0;
            uint64_t m = frac;

            while ((m & (UINT64_C(1) << 52)) == 0) {
                m <<= 1;
                ++lz;
            }
            int qexp = 16383 - 1022 - lz;
            uint64_t qfrac = m & UINT64_C(0x000fffffffffffff);

            q.hi = (sign << 63) | ((uint64_t)qexp << 48) | (qfrac >> 4);
            q.lo = qfrac << 60;
        }
    } else {
        int qexp = exp - 1023 + 16383;

        q.hi = (sign << 63) | ((uint64_t)qexp << 48) | (frac >> 4);
        q.lo = frac << 60;
    }
    memcpy(&out, &q, sizeof(out));
    return out;
}

static uint64_t ld_to_f64_bits(long double ld, struct micros_fenv_state *env)
{
    struct f128_bits q;
    uint64_t sign;
    int qexp;
    uint64_t frac_hi;

    memcpy(&q, &ld, sizeof(q));
    sign = q.hi >> 63;
    qexp = (int)((q.hi >> 48) & 0x7fffU);
    frac_hi = q.hi & UINT64_C(0x0000ffffffffffff);
    if (qexp == 0x7fff) {
        if (frac_hi != 0 || q.lo != 0) {
            if ((frac_hi & (UINT64_C(1) << 47)) == 0 && env != NULL) {
                env->excepts |= MICROS_FE_INVALID;
            }
            uint64_t payload = ((frac_hi << 4) | (q.lo >> 60)) & UINT64_C(0x000fffffffffffff);

            return (sign << 63) | UINT64_C(0x7ff8000000000000) | payload;
        }
        return (sign << 63) | UINT64_C(0x7ff0000000000000);
    }
    if (qexp == 0) {
        if (frac_hi == 0 && q.lo == 0) {
            return sign << 63;
        }
        return micros_sfp_f64_round_pack(sign, -100, UINT64_C(1) << 62, env);
    }
    int dexp = qexp - 16383 + 1023;
    uint64_t sig = (UINT64_C(1) << 62)
        | (frac_hi << 14)
        | (q.lo >> 50)
        | ((q.lo & ((UINT64_C(1) << 50) - 1ULL)) != 0 ? 1ULL : 0ULL);

    if (dexp > 2050) {
        dexp = 2050;
    } else if (dexp < -100) {
        dexp = -100;
    }
    return micros_sfp_f64_round_pack(sign, dexp, sig, env);
}

long double __extenddftf2(double a);
long double __extendsftf2(float a);
double __trunctfdf2(long double a);
float __trunctfsf2(long double a);
long double __addtf3(long double a, long double b);
long double __subtf3(long double a, long double b);
long double __multf3(long double a, long double b);
long double __divtf3(long double a, long double b);
long double __negtf2(long double a);
int __eqtf2(long double a, long double b);
int __netf2(long double a, long double b);
int __lttf2(long double a, long double b);
int __letf2(long double a, long double b);
int __gttf2(long double a, long double b);
int __getf2(long double a, long double b);
int __unordtf2(long double a, long double b);
int32_t __fixtfsi(long double a);
int64_t __fixtfdi(long double a);
uint32_t __fixunstfsi(long double a);
uint64_t __fixunstfdi(long double a);
long double __floatsitf(int32_t v);
long double __floatditf(int64_t v);
long double __floatunsitf(uint32_t v);
long double __floatunditf(uint64_t v);

long double __extenddftf2(double a) { return f64_bits_to_ld(dbl_to_u64(a), micros_posix_fenv_current()); }
long double __extendsftf2(float a) { return __extenddftf2(__extendsfdf2(a)); }
double __trunctfdf2(long double a) { return u64_to_dbl(ld_to_f64_bits(a, micros_posix_fenv_current())); }
float __trunctfsf2(long double a) { return __truncdfsf2(__trunctfdf2(a)); }
long double __addtf3(long double a, long double b) { return __extenddftf2(__adddf3(__trunctfdf2(a), __trunctfdf2(b))); }
long double __subtf3(long double a, long double b) { return __extenddftf2(__subdf3(__trunctfdf2(a), __trunctfdf2(b))); }
long double __multf3(long double a, long double b) { return __extenddftf2(__muldf3(__trunctfdf2(a), __trunctfdf2(b))); }
long double __divtf3(long double a, long double b) { return __extenddftf2(__divdf3(__trunctfdf2(a), __trunctfdf2(b))); }
long double __negtf2(long double a)
{
    struct f128_bits q;
    long double out;

    memcpy(&q, &a, sizeof(q));
    q.hi ^= UINT64_C(0x8000000000000000);
    memcpy(&out, &q, sizeof(out));
    return out;
}
int __eqtf2(long double a, long double b) { return __eqdf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __netf2(long double a, long double b) { return __nedf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __lttf2(long double a, long double b) { return __ltdf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __letf2(long double a, long double b) { return __ledf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __gttf2(long double a, long double b) { return __gtdf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __getf2(long double a, long double b) { return __gedf2(__trunctfdf2(a), __trunctfdf2(b)); }
int __unordtf2(long double a, long double b) { return __unorddf2(__trunctfdf2(a), __trunctfdf2(b)); }
int32_t __fixtfsi(long double a) { return __fixdfsi(__trunctfdf2(a)); }
int64_t __fixtfdi(long double a) { return __fixdfdi(__trunctfdf2(a)); }
uint32_t __fixunstfsi(long double a) { return __fixunsdfsi(__trunctfdf2(a)); }
uint64_t __fixunstfdi(long double a) { return __fixunsdfdi(__trunctfdf2(a)); }
long double __floatsitf(int32_t v) { return __extenddftf2(__floatsidf(v)); }
long double __floatditf(int64_t v) { return __extenddftf2(__floatdidf(v)); }
long double __floatunsitf(uint32_t v) { return __extenddftf2(__floatunsidf(v)); }
long double __floatunditf(uint64_t v) { return __extenddftf2(__floatundidf(v)); }
