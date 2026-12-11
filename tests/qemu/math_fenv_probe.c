#include <cpio.h>
#include <ctype.h>
#include <dirent.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <monetary.h>
#include <net/if.h>
#include <nl_types.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/endian.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tar.h>
#include <tgmath.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>

#pragma STDC FENV_ACCESS ON

#if !defined(__STDC_NO_COMPLEX__) || !defined(__STDC_NO_THREADS__)
#error "Expected __STDC_NO_COMPLEX__ and __STDC_NO_THREADS__ to be defined on micros"
#endif

static bool near_d(double got, double want, double tol)
{
    return !isnan(got) && fabs(got - want) <= tol;
}

static void *fenv_worker(void *arg)
{
    int *ok = (int *)arg;

    *ok = 0;
    if (fegetround() != FE_TONEAREST || fetestexcept(FE_ALL_EXCEPT) != 0) {
        return NULL;
    }
    if (fesetround(FE_UPWARD) != 0 || fegetround() != FE_UPWARD) {
        return NULL;
    }
    volatile double a = 1.0;
    volatile double b = 0.0;
    volatile double inf = a / b;

    if (!isinf(inf) || fetestexcept(FE_DIVBYZERO) == 0) {
        return NULL;
    }
    *ok = 1;
    return NULL;
}

static int check_softfp_and_fenv(void)
{
    volatile double one = 1.0;
    volatile double three = 3.0;
    volatile double zero = 0.0;
    volatile double big = 1e300;
    volatile double tiny = 1e-300;
    volatile double q_down;
    volatile double q_up;
    fenv_t saved;
    pthread_t th;
    int worker_ok = 0;

    if (fesetenv(FE_DFL_ENV) != 0) return 1;
    if (fegetround() != FE_TONEAREST || fetestexcept(FE_ALL_EXCEPT) != 0) return 2;

    if (fesetround(FE_DOWNWARD) != 0) return 3;
    q_down = one / three;
    if (fesetround(FE_UPWARD) != 0) return 4;
    q_up = one / three;
    if (!(q_down < q_up)) return 5;
    if (rint(2.5) != 3.0 || rint(-2.5) != -2.0) return 6;
    if (fesetround(FE_TOWARDZERO) != 0 || rint(-2.9) != -2.0) return 7;
    if (fesetround(FE_TONEAREST) != 0 || rint(2.5) != 2.0 || rint(3.5) != 4.0) return 8;

    /* Exception flags */
    (void)feclearexcept(FE_ALL_EXCEPT);
    volatile double r_inf = one / zero;
    if (!isinf(r_inf) || fetestexcept(FE_DIVBYZERO) == 0) return 9;

    (void)feclearexcept(FE_ALL_EXCEPT);
    volatile double r_nan = zero / zero;
    if (!isnan(r_nan) || fetestexcept(FE_INVALID) == 0) return 10;

    (void)feclearexcept(FE_ALL_EXCEPT);
    volatile double r_ov = big * big;
    if (!isinf(r_ov) || fetestexcept(FE_OVERFLOW | FE_INEXACT) != (FE_OVERFLOW | FE_INEXACT)) return 11;

    (void)feclearexcept(FE_ALL_EXCEPT);
    volatile double r_uv = tiny * tiny;
    if (r_uv != 0.0 || fetestexcept(FE_UNDERFLOW | FE_INEXACT) != (FE_UNDERFLOW | FE_INEXACT)) return 12;

    /* feholdexcept + feupdateenv */
    (void)feclearexcept(FE_ALL_EXCEPT);
    (void)feraiseexcept(FE_INEXACT);
    if (feholdexcept(&saved) != 0 || fetestexcept(FE_ALL_EXCEPT) != 0) return 13;
    (void)feraiseexcept(FE_DIVBYZERO);
    if (feupdateenv(&saved) != 0) return 14;
    if (fetestexcept(FE_INEXACT | FE_DIVBYZERO) != (FE_INEXACT | FE_DIVBYZERO)) return 15;
    (void)feclearexcept(FE_ALL_EXCEPT);

    /* Per-thread fenv isolation across >16 sequential thread lifecycles (O(1) slot reuse) */
    for (int round = 0; round < 20; ++round) {
        worker_ok = 0;
        if (pthread_create(&th, NULL, fenv_worker, &worker_ok) != 0) return 16;
        if (pthread_join(th, NULL) != 0 || worker_ok != 1) return 17;
        if (fegetround() != FE_TONEAREST || fetestexcept(FE_ALL_EXCEPT) != 0) return 18;
    }

    /* Float + integer + long double conversions (subnormal, rounding, unsigned, negation) */
    volatile float fa = 1.5f;
    volatile float fb = 2.25f;
    volatile float fc = fa * fb + 0.125f;
    if (fc != 3.5f || (int)fc != 3) return 19;
    volatile long double ld = (long double)one + (long double)three;
    if ((double)ld != 4.0) return 20;
    volatile double tiny_sub = ldexp(1.0, -1074);
    volatile long double ld_sub = (long double)tiny_sub;
    if ((double)ld_sub != tiny_sub) return 21;
    volatile long double ld_tenth = 0.1L;
    if ((double)ld_tenth != 0.1) return 22;
    volatile uint64_t u64_in = 123456789ULL;
    volatile long double ld_u64 = (long double)u64_in;
    if ((uint64_t)ld_u64 != 123456789ULL || (unsigned int)ld != 4U) return 23;
    volatile long double ld_neg = -ld;
    if ((double)ld_neg != -4.0) return 24;
    return 0;
}

static int check_math_functions(void)
{
    int exp_i = 0;
    double ip = 0.0;
    int quo = 0;

    if (fpclassify(0.0) != FP_ZERO || fpclassify((double)INFINITY) != FP_INFINITE
        || fpclassify((double)NAN) != FP_NAN || fpclassify(1.0) != FP_NORMAL) {
        return 30;
    }
    if (!signbit(-0.0) || signbit(0.0) || !isunordered(1.0, (double)NAN) || !isgreater(2.0, 1.0)) {
        return 31;
    }
    /* Single evaluation check for isgreater / islessgreater */
    {
        double arr_a[2] = {3.0, 0.0};
        double arr_b[2] = {1.0, 5.0};
        double *pa = arr_a;
        double *pb = arr_b;

        if (!isgreater(*pa++, *pb++) || pa != arr_a + 1 || pb != arr_b + 1) {
            return 31;
        }
        if (!islessgreater(*pa++, *pb++) || pa != arr_a + 2 || pb != arr_b + 2) {
            return 31;
        }
    }
    if (!near_d(sqrt(2.0), M_SQRT2, 1e-15) || !near_d((double)sqrtf(9.0f), 3.0, 1e-6)) return 32;
    if (!near_d(cbrt(27.0), 3.0, 1e-14) || !near_d(cbrt(-8.0), -2.0, 1e-14)) return 33;
    if (!near_d(hypot(3.0, 4.0), 5.0, 1e-15) || !isinf(hypot((double)INFINITY, (double)NAN))) return 34;
    if (!near_d(fma(1.0 + ldexp(1.0, -52), 1.0 + ldexp(1.0, -52), -1.0 - ldexp(1.0, -51)),
                ldexp(1.0, -104), 1e-35)) {
        return 35;
    }
    if (!near_d(exp(1.0), M_E, 1e-14) || !near_d(exp2(10.0), 1024.0, 1e-12)
        || !near_d(expm1(1e-7), 1.00000005e-7, 1e-15)) {
        return 36;
    }
    if (!near_d(log(M_E), 1.0, 1e-14) || !near_d(log2(1024.0), 10.0, 1e-13)
        || !near_d(log10(1000.0), 3.0, 1e-13) || !near_d(log1p(1e-7), 9.9999995e-8, 1e-15)) {
        return 37;
    }
    if (!near_d(pow(2.5, 3.5), 24.705294220065465, 1e-12) || pow(1.0, (double)NAN) != 1.0) return 38;
    if (!near_d(sin(M_PI_2), 1.0, 1e-14) || !near_d(cos(M_PI), -1.0, 1e-14)
        || !near_d(tan(M_PI_4), 1.0, 1e-14)) {
        return 39;
    }
    if (!near_d(asin(0.5), M_PI / 6.0, 1e-14) || !near_d(acos(0.5), M_PI / 3.0, 1e-14)
        || !near_d(atan(1.0), M_PI_4, 1e-14) || !near_d(atan2(1.0, -1.0), 3.0 * M_PI_4, 1e-14)) {
        return 40;
    }
    if (!near_d(sinh(1.0), 1.1752011936438014, 1e-14) || !near_d(cosh(1.0), 1.5430806348152437, 1e-14)
        || !near_d(tanh(1.0), 0.7615941559557649, 1e-14)) {
        return 41;
    }
    if (!near_d(asinh(1.1752011936438014), 1.0, 1e-13) || !near_d(acosh(1.5430806348152437), 1.0, 1e-13)
        || !near_d(atanh(0.5), 0.5493061443340548, 1e-14)) {
        return 42;
    }
    if (!near_d(erf(1.0), 0.8427007929497149, 1e-13) || !near_d(erfc(2.0), 0.004677734981047266, 1e-14)) {
        return 43;
    }
    if (!near_d(tgamma(5.0), 24.0, 1e-12) || !near_d(lgamma(5.0), log(24.0), 1e-12) || signgam != 1) {
        return 44;
    }
    if (!near_d(j0(0.0), 1.0, 1e-12) || !near_d(j1(0.0), 0.0, 1e-12)
        || !near_d(jn(2, 2.0), 0.3528340286156377, 1e-10)
        || !near_d(y0(1.0), 0.0882569642156769, 1e-10)
        || !near_d(y1(1.0), -0.7812128213002887, 1e-10)
        || !near_d(yn(2, 2.0), -0.6174081041906827, 1e-10)) {
        return 44;
    }
    errno = 0;
    if (!isinf(y1(1e-309)) || errno != ERANGE) {
        return 44;
    }
    if (!near_d(frexp(12.0, &exp_i), 0.75, 1e-15) || exp_i != 4 || ldexp(0.75, 4) != 12.0) return 45;
    if (!near_d(modf(-3.25, &ip), -0.25, 1e-15) || ip != -3.0) return 46;
    if (!near_d(fmod(5.5, 2.0), 1.5, 1e-15) || !near_d(remquo(10.5, 3.0, &quo), -1.5, 1e-15)
        || (quo & 7) != 4 || !near_d(remquo(10.3, 3.0, &quo), 1.3, 1e-14) || (quo & 7) != 3) {
        return 47;
    }
    if (nextafter(1.0, 2.0) <= 1.0 || nexttoward(1.0, 2.0L) <= 1.0) return 48;
    if (!near_d((double)sqrtl(16.0L), 4.0, 1e-14) || !near_d((double)fabsl(-3.5L), 3.5, 1e-14)) return 50;

    errno = 0;
    if (!isnan(sqrt(-1.0)) || errno != EDOM) return 49;
    return 0;
}

static int check_strtod_and_printf(void)
{
    char buf[64];
    char *end = NULL;
    double d;
    float f;

    errno = 0;
    d = strtod("  -3.141592653589793xyz", &end);
    if (!near_d(d, -M_PI, 1e-15) || strcmp(end, "xyz") != 0 || errno != 0) return 60;

    d = strtod("0x1.8p+1", &end);
    if (d != 3.0 || *end != '\0') return 61;

    f = strtof("1.25e2", &end);
    if (f != 125.0f || *end != '\0') return 62;

    if (!near_d(atof("42.5"), 42.5, 1e-15)) return 63;

    errno = 0;
    d = strtod("1e500", &end);
    if (!isinf(d) || errno != ERANGE) return 64;

    if (snprintf(buf, sizeof(buf), "%.6f", M_PI) != 8 || strcmp(buf, "3.141593") != 0) return 65;
    if (snprintf(buf, sizeof(buf), "%+8.2f", 9.999) != 8 || strcmp(buf, "  +10.00") != 0) return 66;
    if (snprintf(buf, sizeof(buf), "%.3e", 0.000123456) != 9 || strcmp(buf, "1.235e-04") != 0) return 67;
    if (snprintf(buf, sizeof(buf), "%.4g", 12.5) != 4 || strcmp(buf, "12.5") != 0) return 68;
    if (snprintf(buf, sizeof(buf), "%a", 1.5) != 8 || strcmp(buf, "0x1.8p+0") != 0) return 69;
    if (snprintf(buf, sizeof(buf), "%.2f %.2F", (double)INFINITY, (double)NAN) != 7
        || strcmp(buf, "inf NAN") != 0) {
        return 70;
    }
    if (snprintf(buf, sizeof(buf), "%.2Lf %d", 3.25L, 77) != 7 || strcmp(buf, "3.25 77") != 0) {
        return 71;
    }

    /* RV64 soft-float scanf (%f/%lf/%Lf/%a + ERANGE) and UTF-8 %ls/%l[...]/EILSEQ */
    {
        float sf = 0.0f;
        double sd = 0.0;
        long double sld = 0.0L;
        wchar_t ws[16] = {0};
        char bad_u8[4] = "\xff\xfe";
        FILE *fp;

        if (sscanf(" -2.5 3.25 0x1.8p+1", "%f %lf %La", &sf, &sd, &sld) != 3
            || sf != -2.5f || sd != 3.25 || sld != 3.0L) {
            return 72;
        }
        errno = 0;
        if (sscanf("1e500", "%lf", &sd) != 1 || !isinf(sd) || errno != ERANGE) {
            return 73;
        }
        if (setlocale(LC_CTYPE, "C.UTF-8") == NULL) {
            return 74;
        }
        if (sscanf("caf\xc3\xa9", "%4ls", ws) != 1 || wcscmp(ws, L"caf\x00e9") != 0) {
            (void)setlocale(LC_CTYPE, "C");
            return 75;
        }
        if (sscanf("caf\xc3\xa8", "%l[caf\xc3\xa9]", ws) != 1 || wcscmp(ws, L"caf") != 0) {
            (void)setlocale(LC_CTYPE, "C");
            return 76;
        }
        if (sscanf("\xc3\xa8\xc3\xa9", "%l[^\xc3\xa9]", ws) != 1 || wcscmp(ws, L"\x00e8") != 0) {
            (void)setlocale(LC_CTYPE, "C");
            return 77;
        }
        fp = fmemopen(bad_u8, 2, "r");
        if (fp == NULL) {
            (void)setlocale(LC_CTYPE, "C");
            return 78;
        }
        errno = 0;
        if (fscanf(fp, "%ls", ws) != EOF || errno != EILSEQ || !ferror(fp)) {
            fclose(fp);
            (void)setlocale(LC_CTYPE, "C");
            return 79;
        }
        fclose(fp);
        (void)setlocale(LC_CTYPE, "C");
    }

    /* getdelim growth >128B, *lineptr!=NULL && *n==0, stale ferror, vfscanf errors, EMFILE */
    {
        char big[200];
        FILE *fp;
        char *line = NULL;
        size_t cap = 0;
        int dummy = 0;

        memset(big, 'x', 180);
        big[180] = '\n';
        memcpy(big + 181, "end", 3);
        fp = fmemopen(big, 184, "r");
        if (fp == NULL) return 80;
        errno = 0;
        if (getdelim(NULL, &cap, '\n', fp) != -1 || errno != EINVAL) {
            fclose(fp);
            return 81;
        }
        line = (char *)malloc(4);
        cap = 0;
        if (line == NULL || getline(&line, &cap, fp) != 181 || cap < 182
            || line[0] != 'x' || line[180] != '\n' || line[181] != '\0') {
            free(line);
            fclose(fp);
            return 82;
        }
        if (fputc('z', fp) != EOF || !ferror(fp)
            || getline(&line, &cap, fp) != 3 || strcmp(line, "end") != 0 || !ferror(fp)) {
            free(line);
            fclose(fp);
            return 83;
        }
        free(line);
        fclose(fp);

        fp = fmemopen(big, 4, "r");
        if (fp == NULL || fwide(fp, 0) != 0 || fscanf(fp, "") != 0 || fwide(fp, 0) >= 0) {
            if (fp != NULL) fclose(fp);
            return 84;
        }
        fclose(fp);
        {
            char *mb = NULL;
            size_t ms = 0;

            fp = open_memstream(&mb, &ms);
            if (fp == NULL || fwide(fp, 0) >= 0) {
                if (fp != NULL) fclose(fp);
                free(mb);
                return 84;
            }
            fclose(fp);
            free(mb);
        }

        fp = fmemopen(big, 8, "w");
        if (fp == NULL) return 85;
        errno = 0;
        if (fscanf(fp, "%d", &dummy) != EOF || errno != EBADF || !ferror(fp)) {
            fclose(fp);
            return 86;
        }
        clearerr(fp);
        line = NULL;
        cap = 0;
        errno = 0;
        if (getline(&line, &cap, fp) != -1 || errno != EBADF || !ferror(fp)) {
            free(line);
            fclose(fp);
            return 87;
        }
        free(line);
        fclose(fp);
    }
    {
        FILE *slots[FOPEN_MAX];
        size_t opened = 0;
        char dummy[4] = "x";
        char *sentinel_buf = dummy;
        size_t sentinel_sz = 777U;
        FILE *fail_fp;

        memset(slots, 0, sizeof(slots));
        for (size_t i = 0; i < FOPEN_MAX; ++i) {
            FILE *s = fmemopen(dummy, 1, "r");

            if (s == NULL) break;
            slots[opened++] = s;
        }
        errno = 0;
        fail_fp = open_memstream(&sentinel_buf, &sentinel_sz);
        for (size_t i = 0; i < opened; ++i) {
            fclose(slots[i]);
        }
        if (fail_fp != NULL || errno != EMFILE || sentinel_buf != dummy || sentinel_sz != 777U) {
            if (fail_fp != NULL) fclose(fail_fp);
            return 88;
        }
    }
    return 0;
}

static int qe_pipe_fd = -1;

static void qe_first(void)
{
    if (qe_pipe_fd >= 0) {
        (void)write(qe_pipe_fd, "1", 1);
    }
}

static void qe_second(void)
{
    if (qe_pipe_fd >= 0) {
        (void)write(qe_pipe_fd, "2", 1);
    }
}

static int cmp_i32_ctx(const void *a, const void *b, void *arg)
{
    int va = *(const int *)a;
    int vb = *(const int *)b;
    int dir = *(const int *)arg;

    return dir * ((va > vb) - (va < vb));
}

static int sel_no_dots(const struct dirent *d)
{
    return d->d_name[0] != '.';
}

static __attribute__((noinline)) int check_issue8_headers(void)
{
    /* 1. <endian.h> / <sys/endian.h> */
    uint32_t (*be32_fn)(uint32_t) = htobe32;

    if (BYTE_ORDER != LITTLE_ENDIAN || LITTLE_ENDIAN == BIG_ENDIAN) return 101;
    if (htobe16(0x1234U) != 0x3412U || be16toh(0x3412U) != 0x1234U
        || htole16(0x1234U) != 0x1234U || le16toh(0x1234U) != 0x1234U
        || be32_fn(UINT32_C(0x12345678)) != UINT32_C(0x78563412)
        || be32toh(UINT32_C(0x78563412)) != UINT32_C(0x12345678)
        || htole32(UINT32_C(0x12345678)) != UINT32_C(0x12345678)
        || le32toh(UINT32_C(0x12345678)) != UINT32_C(0x12345678)
        || htobe64(UINT64_C(0x0102030405060708)) != UINT64_C(0x0807060504030201)
        || be64toh(UINT64_C(0x0807060504030201)) != UINT64_C(0x0102030405060708)
        || htole64(UINT64_C(0x0102030405060708)) != UINT64_C(0x0102030405060708)
        || le64toh(UINT64_C(0x0102030405060708)) != UINT64_C(0x0102030405060708)) {
        return 102;
    }

    /* 2. <tar.h> & <cpio.h> constants */
    if (strcmp(TMAGIC, "ustar") != 0 || TMAGLEN != 6 || strcmp(TVERSION, "00") != 0
        || REGTYPE != '0' || DIRTYPE != '5' || SYMTYPE != '2' || TSUID != 04000
        || strcmp(MAGIC, "070707") != 0 || C_ISREG != 0100000 || C_ISDIR != 0040000) {
        return 103;
    }

    /* 3. <tgmath.h> real type-generic dispatch (incl. int -> double per C17 7.25p3) */
    {
        float sf = sqrt(16.0f);
        double sd = sqrt(16);
        long double sld = sqrt(16.0L);
        double pd = pow(2, 3.0f);

        if (sizeof(sqrt(16.0f)) != sizeof(float)
            || sizeof(sqrt(16)) != sizeof(double)
            || sizeof(sqrt(16.0L)) != sizeof(long double)
            || sizeof(pow(2, 3.0f)) != sizeof(double)
            || sf != 4.0f || sd != 4.0 || sld != 4.0L || pd != 8.0
            || fabs(-3.5f) != 3.5f || fma(2.0f, 3.0f, 4.0f) != 10.0f) {
            return 104;
        }
    }

    /* 4. <uchar.h>: UTF-16 surrogate pair + UTF-32 round-trip under C.UTF-8 */
    {
        const char grin[] = "\xf0\x9f\x98\x80";
        mbstate_t st = {0};
        char16_t c16 = 0;
        char32_t c32 = 0;
        char mb[8] = {0};

        if (setlocale(LC_CTYPE, "C.UTF-8") == NULL) return 105;
        if (mbrtoc16(&c16, grin, 4U, &st) != 4U || c16 != 0xD83DU
            || mbrtoc16(&c16, grin + 4, 0U, &st) != (size_t)-3 || c16 != 0xDE00U) {
            (void)setlocale(LC_CTYPE, "C");
            return 106;
        }
        if (c16rtomb(mb, 0xD83DU, &st) != 0U
            || c16rtomb(mb, 0xDE00U, &st) != 4U || memcmp(mb, grin, 4U) != 0) {
            (void)setlocale(LC_CTYPE, "C");
            return 107;
        }
        memset(&st, 0, sizeof(st));
        if (mbrtoc32(&c32, grin, 4U, &st) != 4U || c32 != 0x1F600U
            || c32rtomb(mb, 0x1F600U, &st) != 4U || memcmp(mb, grin, 4U) != 0) {
            (void)setlocale(LC_CTYPE, "C");
            return 108;
        }
        (void)setlocale(LC_CTYPE, "C");
    }

    /* 5. <monetary.h>: strfmon & strfmon_l */
    {
        char mbuf[64];
        locale_t loc = newlocale(LC_ALL_MASK, "C", (locale_t)0);

        if (loc == (locale_t)0) return 109;
        if (strfmon(mbuf, sizeof(mbuf), "%(#6.2n|%=*#5.2i", -42.1, 7.5) != 21
            || strcmp(mbuf, "(    42.10)| ****7.50") != 0) {
            freelocale(loc);
            return 110;
        }
        if (strfmon_l(mbuf, sizeof(mbuf), loc, "%.0n", 12.6) != 2 || strcmp(mbuf, "13") != 0) {
            freelocale(loc);
            return 111;
        }
        errno = 0;
        if (strfmon(mbuf, 3U, "%n", 1234.56) != -1 || errno != E2BIG) {
            freelocale(loc);
            return 112;
        }
        freelocale(loc);
    }

    /* 6. <net/if.h>: loopback interface discovery */
    {
        char ifname[IF_NAMESIZE];
        struct if_nameindex *list;

        if (if_nametoindex("lo") != 1U || if_nametoindex("eth9") != 0U) return 113;
        if (if_indextoname(1U, ifname) != ifname || strcmp(ifname, "lo") != 0) return 114;
        errno = 0;
        if (if_indextoname(99U, ifname) != NULL || errno != ENXIO) return 115;
        list = if_nameindex();
        if (list == NULL || list[0].if_index != 1U || strcmp(list[0].if_name, "lo") != 0
            || list[1].if_index != 0U || list[1].if_name != NULL) {
            if_freenameindex(list);
            return 116;
        }
        if_freenameindex(list);
    }

    /* 7. <nl_types.h>: catopen (direct + NLSPATH), catgets (hit + ENOMSG miss), catclose */
    {
        FILE *fp = fopen("/i8.cat", "w");
        nl_catd cat;
        int ok = 0;

        if (fp == NULL) return 117;
        (void)fputs("$quote \"\n$set 1\n1 \"Ready\"\n$set 2\n3 \"Done\"\n", fp);
        fclose(fp);
        if (setenv("NLSPATH", "/%N.cat", 1) == 0) {
            cat = catopen("i8", NL_CAT_LOCALE);
            if (cat != (nl_catd)-1) {
                errno = 0;
                if (strcmp(catgets(cat, 1, 1, "fb"), "Ready") == 0
                    && strcmp(catgets(cat, 2, 3, "fb"), "Done") == 0
                    && strcmp(catgets(cat, 9, 9, "fb"), "fb") == 0 && errno == ENOMSG
                    && catclose(cat) == 0) {
                    ok = 1;
                } else {
                    (void)catclose(cat);
                }
            }
            (void)unsetenv("NLSPATH");
        }
        (void)remove("/i8.cat");
        if (!ok) return 118;
        errno = 0;
        if (catclose((nl_catd)-1) != -1 || errno != EBADF) return 119;
    }
    return 0;
}

static __attribute__((noinline)) int check_issue8_fs(void)
{
    /* mkdtemp, mkstemp, mkostemp (O_CLOEXEC|O_APPEND + O_SYNC/half-bit EINVAL), realpath, scandir */
    char dtmpl[] = "/i8d_XXXXXX";
    char ftmpl[64];
    char rbuf[PATH_MAX];
    char *ralloc = NULL;
    int fd = -1;
    struct stat st;
    int ok = 0;

    if (mkdtemp(dtmpl) != dtmpl || stat(dtmpl, &st) != 0
        || !S_ISDIR(st.st_mode) || (st.st_mode & 0777) != 0700) {
        return 120;
    }
    snprintf(ftmpl, sizeof(ftmpl), "%s/f_XXXXXX", dtmpl);
    fd = mkostemp(ftmpl, O_CLOEXEC | O_APPEND);
    if (fd < 0) goto cleanup_fs;
    if (fstat(fd, &st) != 0 || (st.st_mode & 0777) != 0600
        || (fcntl(fd, F_GETFD) & FD_CLOEXEC) == 0
        || (fcntl(fd, F_GETFL) & O_APPEND) == 0) {
        close(fd);
        goto cleanup_fs;
    }
    close(fd);
    fd = -1;

    /* Invalid mkostemp flags (O_TRUNC, O_SYNC, half-bit 0x1000) -> EINVAL without mutating template */
    {
        char bad[] = "/i8b_XXXXXX";

        errno = 0;
        if (mkostemp(bad, O_TRUNC) != -1 || errno != EINVAL || strcmp(bad, "/i8b_XXXXXX") != 0) {
            goto cleanup_fs;
        }
        errno = 0;
        if (mkostemp(bad, O_SYNC) != -1 || errno != EINVAL || strcmp(bad, "/i8b_XXXXXX") != 0) {
            goto cleanup_fs;
        }
        errno = 0;
        if (mkostemp(bad, 0x1000) != -1 || errno != EINVAL || strcmp(bad, "/i8b_XXXXXX") != 0) {
            goto cleanup_fs;
        }
    }

    /* Symlink + realpath + ELOOP + scandir/alphasort */
    {
        char slink[64];
        char loop1[64];
        char loop2[64];
        struct dirent **ents = NULL;
        int nents;

        snprintf(slink, sizeof(slink), "%s/link", dtmpl);
        snprintf(loop1, sizeof(loop1), "%s/lp1", dtmpl);
        snprintf(loop2, sizeof(loop2), "%s/lp2", dtmpl);
        if (symlink(ftmpl, slink) != 0 || symlink("lp2", loop1) != 0
            || symlink("lp1", loop2) != 0) {
            goto cleanup_fs;
        }
        if (realpath(slink, rbuf) != rbuf || strcmp(rbuf, ftmpl) != 0) {
            goto cleanup_links;
        }
        ralloc = realpath(slink, NULL);
        if (ralloc == NULL || strcmp(ralloc, ftmpl) != 0) {
            free(ralloc);
            goto cleanup_links;
        }
        free(ralloc);
        errno = 0;
        if (realpath(loop1, rbuf) != NULL || errno != ELOOP) {
            goto cleanup_links;
        }
        nents = scandir(dtmpl, &ents, sel_no_dots, alphasort);
        if (nents == 4 && strcmp(ents[0]->d_name, ftmpl + strlen(dtmpl) + 1U) == 0
            && strcmp(ents[1]->d_name, "link") == 0
            && strcmp(ents[2]->d_name, "lp1") == 0
            && strcmp(ents[3]->d_name, "lp2") == 0) {
            ok = 1;
        }
        for (int i = 0; i < nents; ++i) {
            free(ents[i]);
        }
        free(ents);
    cleanup_links:
        (void)unlink(slink);
        (void)unlink(loop1);
        (void)unlink(loop2);
    }
cleanup_fs:
    if (fd >= 0) close(fd);
    (void)unlink(ftmpl);
    (void)rmdir(dtmpl);
    return ok ? 0 : 121;
}

static __attribute__((noinline)) int check_issue8_proc(void)
{
    /* confstr, getentropy, secure_getenv, at_quick_exit / quick_exit */
    {
        char cbuf[32];
        uint8_t e1[32];
        uint8_t e2[32];

        if (confstr(_CS_PATH, NULL, 0) != 11U
            || confstr(_CS_PATH, cbuf, sizeof(cbuf)) != 11U
            || strcmp(cbuf, "/bin:/sbin") != 0) {
            return 122;
        }
        errno = 0;
        if (confstr(9999, cbuf, sizeof(cbuf)) != 0 || errno != EINVAL) return 123;
        if (getentropy(e1, sizeof(e1)) != 0 || getentropy(e2, sizeof(e2)) != 0
            || memcmp(e1, e2, sizeof(e1)) == 0) {
            return 124;
        }
        errno = 0;
        if (getentropy(e1, GETENTROPY_MAX + 1U) != -1 || errno != EIO) return 125;
        if (setenv("I8_SEC", "yes", 1) != 0
            || secure_getenv("I8_SEC") == NULL
            || strcmp(secure_getenv("I8_SEC"), "yes") != 0) {
            (void)unsetenv("I8_SEC");
            return 126;
        }
        (void)unsetenv("I8_SEC");
    }
    {
        int pfd[2];
        pid_t pid;
        int status = 0;
        char got[4] = {0};

        if (pipe(pfd) != 0) return 127;
        pid = fork();
        if (pid < 0) {
            close(pfd[0]);
            close(pfd[1]);
            return 128;
        }
        if (pid == 0) {
            close(pfd[0]);
            qe_pipe_fd = pfd[1];
            (void)at_quick_exit(qe_first);
            (void)at_quick_exit(qe_second);
            quick_exit(37);
        }
        close(pfd[1]);
        {
            size_t total = 0;

            while (total < 2U) {
                ssize_t r = read(pfd[0], got + total, sizeof(got) - total);

                if (r <= 0) {
                    break;
                }
                total += (size_t)r;
            }
            if (total != 2U || memcmp(got, "21", 2) != 0
                || close(pfd[0]) != 0 || waitpid(pid, &status, 0) != pid
                || !WIFEXITED(status) || WEXITSTATUS(status) != 37) {
                return 129;
            }
        }
    }
    return 0;
}

static __attribute__((noinline)) int check_issue8_strings_and_alloc(void)
{
    char dst[32];
    char sbuf[SIG2STR_MAX];
    int sig = 0;
    int nums[] = {3, -1, 7, 2};
    int dir = -1;
    void *p = NULL;
    void *q = NULL;
    locale_t loc;

    /* String/memory helpers + strsignal + sig2str/str2sig */
    if (strlcpy(dst, "hello", 4U) != 5U || strcmp(dst, "hel") != 0) return 130;
    if (strlcat(dst, "lo!", 7U) != 6U || strcmp(dst, "hello!") != 0) return 131;
    if (memmem("ab\0cd\0ef", 8U, "\0cd", 3U) == NULL) return 132;
    if (stpcpy(dst, "xy") != dst + 2 || strcmp(dst, "xy") != 0) return 133;
    if (stpncpy(dst, "hi", 4U) != dst + 2 || dst[3] != '\0') return 134;
    if (memccpy(dst, "12:34", ':', 5U) != dst + 3 || memcmp(dst, "12:", 3) != 0) return 135;
    if (strcoll("abc", "abd") >= 0 || strxfrm(dst, "abc", sizeof(dst)) != 3U
        || strcmp(dst, "abc") != 0) {
        return 136;
    }
    if (strcmp(strsignal(SIGTERM), "Terminated") != 0
        || sig2str(SIGTERM, sbuf) != 0 || strcmp(sbuf, "TERM") != 0
        || str2sig("RTMIN+2", &sig) != 0 || sig != SIGRTMIN + 2) {
        return 137;
    }

    /* Locale-suffixed string/ctype helpers + inttypes/lldiv */
    loc = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    if (loc == (locale_t)0) return 138;
    if (strcoll_l("a", "b", loc) >= 0 || strxfrm_l(NULL, "hello", 0, loc) != 5U
        || strcasecmp_l("AbC", "aBc", loc) != 0 || strncasecmp_l("AbCd", "aBx", 2U, loc) != 0
        || strerror_l(ENOENT, loc) == NULL
        || !isalpha_l('Z', loc) || tolower_l('A', loc) != 'a' || toupper_l('z', loc) != 'Z') {
        freelocale(loc);
        return 139;
    }
    freelocale(loc);
    {
        lldiv_t ld = lldiv(-17LL, 5LL);
        imaxdiv_t id = imaxdiv(23, 4);
        intmax_t sv = 0;
        char pbuf[32];

        if (ld.quot != -3LL || ld.rem != -2LL || imaxabs(-99) != 99
            || id.quot != 5 || id.rem != 3
            || wcstoimax(L"-42", NULL, 10) != -42 || wcstoumax(L"0x2a", NULL, 0) != 42U
            || sscanf("123456789012", "%" SCNdMAX, &sv) != 1 || sv != 123456789012LL
            || snprintf(pbuf, sizeof(pbuf), "%" PRIdMAX " %" PRIuLEAST16, sv, (uint_least16_t)42) <= 0
            || strcmp(pbuf, "123456789012 42") != 0) {
            return 140;
        }
    }

    /* qsort_r, reallocarray, posix_memalign, aligned_alloc (C17 DR 460 non-multiple & 0 size) */
    qsort_r(nums, 4U, sizeof(nums[0]), cmp_i32_ctx, &dir);
    if (nums[0] != 7 || nums[3] != -1) return 141;

    p = reallocarray(NULL, 8U, sizeof(uint64_t));
    if (p == NULL) return 142;
    errno = 0;
    if (reallocarray(p, SIZE_MAX / 2U, 4U) != NULL || errno != ENOMEM) {
        free(p);
        return 143;
    }
    free(p);

    if (posix_memalign(&p, 3U, 32U) != EINVAL) return 144;
    if (posix_memalign(&p, 64U, 128U) != 0 || ((uintptr_t)p % 64U) != 0) {
        free(p);
        return 145;
    }
    q = aligned_alloc(64U, 100U);
    if (q == NULL || ((uintptr_t)q % 64U) != 0) {
        free(p);
        free(q);
        return 146;
    }
    free(q);
    q = aligned_alloc(64U, 0U);
    if (q == NULL || ((uintptr_t)q % 64U) != 0) {
        free(p);
        free(q);
        return 147;
    }
    free(p);
    free(q);
    return 0;
}

int main(void)
{
    int rc;

    rc = check_softfp_and_fenv();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_math_functions();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_strtod_and_printf();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_issue8_headers();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_issue8_fs();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_issue8_proc();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_issue8_strings_and_alloc();
    if (rc != 0) {
        fprintf(stderr, "math_fenv_probe step %d failed\n", rc);
        return 1;
    }
    printf("MICROS_POSIX_MATH_FENV_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
