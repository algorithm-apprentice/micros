#ifndef _MICROS_POSIX_STDLIB_H
#define _MICROS_POSIX_STDLIB_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 32767

size_t __micros_mb_cur_max(void);
#define MB_CUR_MAX (__micros_mb_cur_max())

typedef struct {
    int quot;
    int rem;
} div_t;

typedef struct {
    long quot;
    long rem;
} ldiv_t;

typedef struct {
    long long quot;
    long long rem;
} lldiv_t;

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void *reallocarray(void *ptr, size_t nelem, size_t elsize);
void *aligned_alloc(size_t alignment, size_t size);
int posix_memalign(void **memptr, size_t alignment, size_t size);
void free(void *ptr);

_Noreturn void abort(void);
_Noreturn void exit(int status);
_Noreturn void _Exit(int status);
_Noreturn void quick_exit(int status);
int atexit(void (*func)(void));
int at_quick_exit(void (*func)(void));

int atoi(const char *nptr);
long atol(const char *nptr);
long long atoll(const char *nptr);
long strtol(const char *restrict nptr, char **restrict endptr, int base);
unsigned long strtoul(const char *restrict nptr, char **restrict endptr, int base);
long long strtoll(const char *restrict nptr, char **restrict endptr, int base);
unsigned long long strtoull(const char *restrict nptr, char **restrict endptr, int base);
double strtod(const char *restrict nptr, char **restrict endptr);
float strtof(const char *restrict nptr, char **restrict endptr);
long double strtold(const char *restrict nptr, char **restrict endptr);
double atof(const char *nptr);

int abs(int x);
long labs(long x);
long long llabs(long long x);
div_t div(int numer, int denom);
ldiv_t ldiv(long numer, long denom);
lldiv_t lldiv(long long numer, long long denom);

void qsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
void qsort_r(
    void *base,
    size_t nel,
    size_t width,
    int (*compar)(const void *, const void *, void *),
    void *arg
);
void *bsearch(
    const void *key,
    const void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);

char *getenv(const char *name);
char *secure_getenv(const char *name);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
int putenv(char *string);

char *realpath(const char *restrict file_name, char *restrict resolved_name);
int mkstemp(char *template);
int mkostemp(char *template, int flags);
char *mkdtemp(char *template);

int rand(void);
int rand_r(unsigned int *seed);
void srand(unsigned int seed);

double drand48(void);
double erand48(unsigned short xsubi[3]);
long jrand48(unsigned short xsubi[3]);
void lcong48(unsigned short param[7]);
long lrand48(void);
long mrand48(void);
long nrand48(unsigned short xsubi[3]);
unsigned short *seed48(unsigned short seed16v[3]);
void srand48(long seedval);

long random(void);
void srandom(unsigned int seed);
char *initstate(unsigned int seed, char *state, size_t size);
char *setstate(char *state);

long a64l(const char *s);
char *l64a(long value);

int posix_openpt(int flags);
int grantpt(int fd);
int unlockpt(int fd);
char *ptsname(int fd);
int ptsname_r(int fd, char *name, size_t size);

int getloadavg(double loadavg[], int nelem);
int getsubopt(char **optionp, char *const *keylistp, char **valuep);
int system(const char *command);

int mblen(const char *s, size_t n);
int mbtowc(wchar_t *restrict pwc, const char *restrict s, size_t n);
int wctomb(char *s, wchar_t wc);
size_t mbstowcs(wchar_t *restrict pwcs, const char *restrict s, size_t n);
size_t wcstombs(char *restrict s, const wchar_t *restrict pwcs, size_t n);

const char *getprogname(void);
void setprogname(const char *progname);
long long strtonum(const char *numstr, long long minval, long long maxval, const char **errstrp);
int mergesort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
int heapsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
unsigned int arc4random(void);
void arc4random_buf(void *buf, size_t nbytes);
unsigned int arc4random_uniform(unsigned int upper_bound);
void setproctitle(const char *fmt, ...);
int reallocarr(void *ptrp, size_t number, size_t size);
#ifndef _MICROS_LOCALE_T_DEFINED
#define _MICROS_LOCALE_T_DEFINED
typedef struct __micros_locale *locale_t;
#endif
double strtod_l(const char *restrict nptr, char **restrict endptr, locale_t loc);

#define HN_DECIMAL      0x01
#define HN_NOSPACE      0x02
#define HN_B            0x04
#define HN_DIVISOR_1000 0x08
#define HN_GETSCALE     0x10
#define HN_AUTOSCALE    0x20

char *getbsize(int *headerlenp, long *blocksizep);
int humanize_number(
    char *buf,
    size_t len,
    int64_t bytes,
    const char *suffix,
    int scale,
    int flags
);
long long strsuftoll(
    const char *desc,
    const char *val,
    long long min,
    long long max
);
long long strsuftollx(
    const char *desc,
    const char *val,
    long long min,
    long long max,
    char *ebuf,
    size_t ebuflen
);
char *devname(dev_t dev, mode_t type);

#endif
