#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
#include <utime.h>
#include "include/bsd/err.h"
const char *getprogname(void);
void setprogname(const char *progname);
char *strsep(char **stringp, const char *delim);
int timingsafe_bcmp(const void *b1, const void *b2, size_t len);
long long strtonum(const char *numstr, long long minval, long long maxval, const char **errstrp);
char *fgetln(FILE *stream, size_t *len);
void setlinebuf(FILE *stream);
int mergesort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));
int heapsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));
unsigned int arc4random(void);
void arc4random_buf(void *buf, size_t nbytes);
unsigned int arc4random_uniform(unsigned int upper_bound);
#else
#include <err.h>
#include <utime.h>
#endif

const char *__progname = "";

const char *getprogname(void)
{
    return __progname != NULL ? __progname : "";
}

void setprogname(const char *progname)
{
    const char *slash;

    if (progname == NULL) {
        __progname = "";
        return;
    }
    slash = strrchr(progname, '/');
    __progname = (slash != NULL) ? (slash + 1) : progname;
}

void vwarnc(int code, const char *fmt, va_list ap)
{
    const char *prog = getprogname();

    if (prog[0] != '\0') {
        (void)fprintf(stderr, "%s: ", prog);
    }
    if (fmt != NULL) {
        (void)vfprintf(stderr, fmt, ap);
        (void)fputs(": ", stderr);
    }
    (void)fprintf(stderr, "%s\n", strerror(code));
}

void warnc(int code, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vwarnc(code, fmt, ap);
    va_end(ap);
}

void vwarn(const char *fmt, va_list ap)
{
    vwarnc(errno, fmt, ap);
}

void warn(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vwarnc(errno, fmt, ap);
    va_end(ap);
}

void vwarnx(const char *fmt, va_list ap)
{
    const char *prog = getprogname();

    if (prog[0] != '\0') {
        (void)fprintf(stderr, "%s: ", prog);
    }
    if (fmt != NULL) {
        (void)vfprintf(stderr, fmt, ap);
    }
    (void)fputc('\n', stderr);
}

void warnx(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vwarnx(fmt, ap);
    va_end(ap);
}

void verrc(int eval, int code, const char *fmt, va_list ap)
{
    vwarnc(code, fmt, ap);
    exit(eval);
}

void errc(int eval, int code, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    verrc(eval, code, fmt, ap);
    va_end(ap);
}

void verr(int eval, const char *fmt, va_list ap)
{
    verrc(eval, errno, fmt, ap);
}

void err(int eval, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    verrc(eval, errno, fmt, ap);
    va_end(ap);
}

void verrx(int eval, const char *fmt, va_list ap)
{
    vwarnx(fmt, ap);
    exit(eval);
}

void errx(int eval, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    verrx(eval, fmt, ap);
    va_end(ap);
}

char *strsep(char **stringp, const char *delim)
{
    char *s;
    char *tok;

    if (stringp == NULL || *stringp == NULL) {
        return NULL;
    }
    s = *stringp;
    tok = s;
    for (;;) {
        char c = *s;
        const char *spanp = delim;

        for (;;) {
            char sc = *spanp++;

            if (sc == c) {
                if (c == '\0') {
                    *stringp = NULL;
                } else {
                    *s = '\0';
                    *stringp = s + 1;
                }
                return tok;
            }
            if (sc == '\0') {
                break;
            }
        }
        ++s;
    }
}

int timingsafe_bcmp(const void *b1, const void *b2, size_t len)
{
    const volatile unsigned char *p1 = (const volatile unsigned char *)b1;
    const volatile unsigned char *p2 = (const volatile unsigned char *)b2;
    unsigned char diff = 0U;

    for (size_t i = 0U; i < len; ++i) {
        diff |= (unsigned char)(p1[i] ^ p2[i]);
    }
    return diff != 0U ? 1 : 0;
}

long long strtonum(
    const char *numstr,
    long long minval,
    long long maxval,
    const char **errstrp
)
{
    long long ll = 0;
    const char *errstr = NULL;
    char *ep = NULL;
    int saved_errno = errno;

    if (minval > maxval) {
        errstr = "invalid";
        errno = EINVAL;
    } else if (numstr == NULL || numstr[0] == '\0') {
        errstr = "invalid";
        errno = EINVAL;
    } else {
        errno = 0;
        ll = strtoll(numstr, &ep, 10);
        if (ep == numstr || *ep != '\0') {
            errstr = "invalid";
            errno = EINVAL;
        } else if ((ll == LLONG_MIN && errno == ERANGE) || ll < minval) {
            errstr = "too small";
            errno = ERANGE;
        } else if ((ll == LLONG_MAX && errno == ERANGE) || ll > maxval) {
            errstr = "too large";
            errno = ERANGE;
        } else {
            errno = saved_errno;
        }
    }
    if (errstrp != NULL) {
        *errstrp = errstr;
    }
    return errstr != NULL ? 0 : ll;
}

void setlinebuf(FILE *stream)
{
    if (stream != NULL) {
        (void)setvbuf(stream, NULL, _IOLBF, 0U);
    }
}

static void bsd_spin_lock(int *lock)
{
    while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE) != 0) {
        /* spin */
    }
}

static void bsd_spin_unlock(int *lock)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

#define BSD_FGETLN_SLOTS 64U

struct bsd_fgetln_slot {
    FILE *fp;
    char *buf;
    size_t cap;
    uint64_t stamp;
    bool busy;
};

static struct bsd_fgetln_slot bsd_fgetln_slots[BSD_FGETLN_SLOTS];
static uint64_t bsd_fgetln_clock = 0U;
static int bsd_fgetln_lock = 0;

char *fgetln(FILE *stream, size_t *len)
{
    struct bsd_fgetln_slot *slot = NULL;
    char *buf = NULL;
    size_t cap = 0U;
    size_t n = 0U;
    int err_out = 0;
    bool failed = false;

    if (stream == NULL || len == NULL) {
        errno = EINVAL;
        return NULL;
    }

    bsd_spin_lock(&bsd_fgetln_lock);
    for (size_t i = 0U; i < BSD_FGETLN_SLOTS; ++i) {
        if (bsd_fgetln_slots[i].fp == stream) {
            slot = &bsd_fgetln_slots[i];
            break;
        }
    }
    if (slot == NULL) {
        for (size_t i = 0U; i < BSD_FGETLN_SLOTS; ++i) {
            if (bsd_fgetln_slots[i].fp == NULL) {
                slot = &bsd_fgetln_slots[i];
                break;
            }
        }
    }
    if (slot == NULL) {
        for (size_t i = 0U; i < BSD_FGETLN_SLOTS; ++i) {
            if (!bsd_fgetln_slots[i].busy
                && (slot == NULL || bsd_fgetln_slots[i].stamp < slot->stamp)) {
                slot = &bsd_fgetln_slots[i];
            }
        }
    }
    if (slot == NULL || slot->busy) {
        bsd_spin_unlock(&bsd_fgetln_lock);
        errno = ENOMEM;
        *len = 0U;
        return NULL;
    }
    slot->fp = stream;
    slot->busy = true;
    slot->stamp = ++bsd_fgetln_clock;
    buf = slot->buf;
    cap = slot->cap;
    bsd_spin_unlock(&bsd_fgetln_lock);

    for (;;) {
        int ch = fgetc(stream);

        if (ch == EOF) {
            if (n == 0U || ferror(stream)) {
                failed = true;
            }
            break;
        }
        if (n >= cap) {
            size_t new_cap;
            char *nb;

            if (cap > SIZE_MAX / 2U) {
                err_out = ENOMEM;
                failed = true;
                break;
            }
            new_cap = cap == 0U ? 128U : cap * 2U;
            nb = (char *)realloc(buf, new_cap);
            if (nb == NULL) {
                err_out = ENOMEM;
                failed = true;
                break;
            }
            buf = nb;
            cap = new_cap;
        }
        buf[n++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }

    bsd_spin_lock(&bsd_fgetln_lock);
    slot->buf = buf;
    slot->cap = cap;
    slot->busy = false;
    bsd_spin_unlock(&bsd_fgetln_lock);

    if (failed) {
        if (err_out != 0) {
            errno = err_out;
        }
        *len = 0U;
        return NULL;
    }
    *len = n;
    return buf;
}

static void bsd_swap_bytes(unsigned char *a, unsigned char *b, size_t size)
{
    for (size_t i = 0U; i < size; ++i) {
        unsigned char t = a[i];

        a[i] = b[i];
        b[i] = t;
    }
}

int heapsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
)
{
    unsigned char *arr = (unsigned char *)base;

    if (size == 0U || compar == NULL || (nmemb > 0U && base == NULL)) {
        errno = EINVAL;
        return -1;
    }
    if (nmemb < 2U) {
        return 0;
    }
    /* Build max-heap bottom-up (O(N) comparisons, O(1) auxiliary space). */
    for (size_t start = nmemb / 2U; start > 0U; --start) {
        size_t root = start - 1U;

        while (root * 2U + 1U < nmemb) {
            size_t child = root * 2U + 1U;

            if (
                child + 1U < nmemb
                && compar(arr + child * size, arr + (child + 1U) * size) < 0
            ) {
                ++child;
            }
            if (compar(arr + root * size, arr + child * size) >= 0) {
                break;
            }
            bsd_swap_bytes(arr + root * size, arr + child * size, size);
            root = child;
        }
    }
    /* Extract maximums from heap tail. */
    for (size_t end = nmemb - 1U; end > 0U; --end) {
        size_t root = 0U;

        bsd_swap_bytes(arr, arr + end * size, size);
        while (root * 2U + 1U < end) {
            size_t child = root * 2U + 1U;

            if (
                child + 1U < end
                && compar(arr + child * size, arr + (child + 1U) * size) < 0
            ) {
                ++child;
            }
            if (compar(arr + root * size, arr + child * size) >= 0) {
                break;
            }
            bsd_swap_bytes(arr + root * size, arr + child * size, size);
            root = child;
        }
    }
    return 0;
}

int mergesort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
)
{
    unsigned char *src = (unsigned char *)base;
    unsigned char *tmp;

    if (size == 0U || compar == NULL || (nmemb > 0U && base == NULL)) {
        errno = EINVAL;
        return -1;
    }
    if (nmemb < 2U) {
        return 0;
    }
    if (nmemb > SIZE_MAX / size) {
        errno = ENOMEM;
        return -1;
    }
    tmp = (unsigned char *)malloc(nmemb * size);
    if (tmp == NULL) {
        errno = ENOMEM;
        return -1;
    }
    /* Stable bottom-up iterative mergesort (O(N log N), zero recursion stack risk). */
    for (size_t width = 1U; width < nmemb; width *= 2U) {
        for (size_t left = 0U; left < nmemb; left += 2U * width) {
            size_t mid = left + width;
            size_t right = left + 2U * width;
            size_t i = left;
            size_t j;
            size_t k = left;

            if (mid > nmemb) {
                mid = nmemb;
            }
            if (right > nmemb) {
                right = nmemb;
            }
            j = mid;
            while (i < mid && j < right) {
                if (compar(src + i * size, src + j * size) <= 0) {
                    memcpy(tmp + k * size, src + i * size, size);
                    ++i;
                } else {
                    memcpy(tmp + k * size, src + j * size, size);
                    ++j;
                }
                ++k;
            }
            while (i < mid) {
                memcpy(tmp + k * size, src + i * size, size);
                ++i;
                ++k;
            }
            while (j < right) {
                memcpy(tmp + k * size, src + j * size, size);
                ++j;
                ++k;
            }
        }
        memcpy(src, tmp, nmemb * size);
    }
    free(tmp);
    return 0;
}

static uint64_t bsd_prng_state = UINT64_C(0x9e3779b97f4a7c15);
static pid_t bsd_prng_pid = -1;
static int bsd_prng_lock = 0;

static void bsd_seed_prng_fallback(pid_t cur_pid)
{
    struct timespec ts = {0, 0};
    uint64_t seed = bsd_prng_state ^ UINT64_C(0x2545f4914f6cdd1d);

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    seed ^= (uint64_t)(uintptr_t)&bsd_prng_state;
    seed ^= ((uint64_t)(uint32_t)cur_pid << 32);
    seed ^= ((uint64_t)ts.tv_sec << 20) ^ (uint64_t)ts.tv_nsec;
    /* SplitMix64 avalanche step so nearby PIDs/timestamps diverge immediately. */
    seed += UINT64_C(0x9e3779b97f4a7c15);
    seed = (seed ^ (seed >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    seed = (seed ^ (seed >> 27)) * UINT64_C(0x94d049bb133111eb);
    seed ^= seed >> 31;
    bsd_prng_state = seed != 0U ? seed : UINT64_C(0x9e3779b97f4a7c15);
    bsd_prng_pid = cur_pid;
}

void arc4random_buf(void *buf, size_t nbytes)
{
    unsigned char *out = (unsigned char *)buf;
    size_t got = 0U;
    int saved_errno;
    int fd;

    if (buf == NULL || nbytes == 0U) {
        return;
    }
    saved_errno = errno;
    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while (got < nbytes) {
            ssize_t r = read(fd, out + got, nbytes - got);

            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r <= 0) {
                break;
            }
            got += (size_t)r;
        }
        (void)close(fd);
    }
    if (got < nbytes) {
        pid_t cur_pid = getpid();

        bsd_spin_lock(&bsd_prng_lock);
        if (bsd_prng_pid != cur_pid) {
            bsd_seed_prng_fallback(cur_pid);
        }
        while (got < nbytes) {
            /* xorshift64* fallback if /dev/urandom is unavailable */
            uint64_t x = bsd_prng_state;

            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            bsd_prng_state = x;
            x *= UINT64_C(0x2545f4914f6cdd1d);
            for (size_t b = 0U; b < 8U && got < nbytes; ++b) {
                out[got++] = (unsigned char)(x >> (b * 8U));
            }
        }
        bsd_spin_unlock(&bsd_prng_lock);
    }
    errno = saved_errno;
}

unsigned int arc4random(void)
{
    uint32_t v = 0U;

    arc4random_buf(&v, sizeof(v));
    return (unsigned int)v;
}

unsigned int arc4random_uniform(unsigned int upper_bound)
{
    uint32_t min;
    uint32_t r;

    if (upper_bound < 2U) {
        return 0U;
    }
    min = (uint32_t)(0U - (uint32_t)upper_bound) % (uint32_t)upper_bound;
    for (;;) {
        r = (uint32_t)arc4random();
        if (r >= min) {
            return (unsigned int)(r % (uint32_t)upper_bound);
        }
    }
}

int utime(const char *path, const struct utimbuf *times)
{
    struct timespec ts[2];

    if (times == NULL) {
        return utimensat(AT_FDCWD, path, NULL, 0);
    }
    ts[0].tv_sec = times->actime;
    ts[0].tv_nsec = 0L;
    ts[1].tv_sec = times->modtime;
    ts[1].tv_nsec = 0L;
    return utimensat(AT_FDCWD, path, ts, 0);
}
