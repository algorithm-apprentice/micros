#include <errno.h>
#include <fenv.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#pragma STDC FENV_ACCESS ON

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
    printf("MICROS_POSIX_MATH_FENV_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
