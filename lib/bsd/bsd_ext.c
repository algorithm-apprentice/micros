#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <syslog.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/err.h"
#include "include/bsd/sys/extattr.h"
#include "include/bsd/util.h"
#define HN_DECIMAL      0x01
#define HN_NOSPACE      0x02
#define HN_B            0x04
#define HN_DIVISOR_1000 0x08
#define HN_GETSCALE     0x10
#define HN_AUTOSCALE    0x20
int uid_from_user(const char *name, uid_t *uid);
int gid_from_group(const char *name, gid_t *gid);
char *getbsize(int *headerlenp, long *blocksizep);
int humanize_number(
    char *buf, size_t len, int64_t bytes, const char *suffix, int scale, int flags
);
long long strsuftollx(
    const char *desc, const char *val, long long min, long long max, char *ebuf, size_t ebuflen
);
long long strsuftoll(const char *desc, const char *val, long long min, long long max);
char *flags_to_string(unsigned long flags, const char *def);
int string_to_flags(char **stringp, unsigned long *setp, unsigned long *clrp);
wchar_t *fgetwln(FILE *restrict stream, size_t *restrict len);
void syslogp(int priority, const char *msgid, const char *sdfmt, const char *message, ...);
int issetugid(void);
char *devname(dev_t dev, mode_t type);
int snprintf_ss(char *restrict s, size_t n, const char *restrict fmt, ...);
int fchroot(int fd);
#else
#include <err.h>
#include <sys/extattr.h>
#include <sys/statvfs.h>
#include <util.h>
#endif

int evasprintf(char **ret, const char *fmt, va_list ap)
{
    va_list copy;
    int needed;
    char *buf;

    if (ret == NULL || fmt == NULL) {
        errno = EINVAL;
        return -1;
    }
    va_copy(copy, ap);
    needed = vsnprintf(NULL, 0U, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        err(1, "evasprintf");
    }
    buf = (char *)emalloc((size_t)needed + 1U);
    (void)vsnprintf(buf, (size_t)needed + 1U, fmt, ap);
    *ret = buf;
    return needed;
}

int easprintf(char **ret, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = evasprintf(ret, fmt, ap);
    va_end(ap);
    return n;
}

int uid_from_user(const char *name, uid_t *uid)
{
    struct passwd *pw;

    if (name == NULL || uid == NULL) {
        return -1;
    }
    pw = getpwnam(name);
    if (pw == NULL) {
        return -1;
    }
    *uid = pw->pw_uid;
    return 0;
}

int gid_from_group(const char *name, gid_t *gid)
{
    struct group *gr;

    if (name == NULL || gid == NULL) {
        return -1;
    }
    gr = getgrnam(name);
    if (gr == NULL) {
        return -1;
    }
    *gid = gr->gr_gid;
    return 0;
}

char *getbsize(int *headerlenp, long *blocksizep)
{
    static char header[32];
    const char *env = getenv("BLOCKSIZE");
    long bsize = 512L;

    if (env != NULL && env[0] != '\0') {
        char *end = NULL;
        long v = strtol(env, &end, 10);

        if (v > 0L && end != env) {
            if (*end == 'k' || *end == 'K') {
                if (v <= LONG_MAX / 1024L) {
                    v *= 1024L;
                }
            } else if (*end == 'm' || *end == 'M') {
                if (v <= LONG_MAX / (1024L * 1024L)) {
                    v *= 1024L * 1024L;
                }
            } else if (*end == 'g' || *end == 'G') {
                if (v <= LONG_MAX / (1024L * 1024L * 1024L)) {
                    v *= 1024L * 1024L * 1024L;
                }
            }
            if (v >= 512L) {
                bsize = v;
            }
        }
    }
    if (bsize == 1024L) {
        (void)snprintf(header, sizeof(header), "1K-blocks");
    } else if (bsize == 1024L * 1024L) {
        (void)snprintf(header, sizeof(header), "1M-blocks");
    } else {
        (void)snprintf(header, sizeof(header), "%ld-blocks", bsize);
    }
    if (blocksizep != NULL) {
        *blocksizep = bsize;
    }
    if (headerlenp != NULL) {
        *headerlenp = (int)strlen(header);
    }
    return header;
}

int humanize_number(
    char *buf,
    size_t len,
    int64_t bytes,
    const char *suffix,
    int scale,
    int flags
)
{
    static const char *const k_prefixes_1024[7] = { "", "K", "M", "G", "T", "P", "E" };
    static const char *const k_prefixes_1000[7] = { "", "k", "M", "G", "T", "P", "E" };
    const char *const *prefixes = ((flags & HN_DIVISOR_1000) != 0)
        ? k_prefixes_1000 : k_prefixes_1024;
    uint64_t divisor = ((flags & HN_DIVISOR_1000) != 0) ? 1000U : 1024U;
    const char *suf = (suffix != NULL) ? suffix : "";
    const char *sep = ((flags & HN_NOSPACE) != 0) ? "" : " ";
    int neg = (bytes < 0) ? 1 : 0;
    uint64_t mag = (bytes < 0) ? ((uint64_t)(-(bytes + 1)) + 1U) : (uint64_t)bytes;
    int maxscale = 6;
    int i = 0;
    uint64_t rem = 0U;
    uint64_t max_val = 1U;

    if (buf == NULL || len == 0U) {
        return -1;
    }
    if (scale < 0 || (scale > maxscale && scale != HN_AUTOSCALE && scale != HN_GETSCALE)) {
        return -1;
    }
    if (scale == HN_AUTOSCALE || scale == HN_GETSCALE) {
        size_t reserve = strlen(suf) + strlen(sep) + (size_t)neg + 2U;
        size_t digits = (len > reserve) ? (len - reserve) : 1U;

        if (digits > 18U) {
            digits = 18U;
        }
        for (size_t d = 0U; d < digits; ++d) {
            max_val *= 10U;
        }
        while (mag >= max_val && i < maxscale) {
            rem = mag % divisor;
            mag /= divisor;
            ++i;
        }
        if (scale == HN_GETSCALE) {
            return i;
        }
    } else {
        while (i < scale) {
            rem = mag % divisor;
            mag /= divisor;
            ++i;
        }
    }

    const char *pfx = (i == 0 && (flags & HN_B) != 0) ? "B" : prefixes[i];
    const char *eff_sep = (pfx[0] != '\0' || suf[0] != '\0') ? sep : "";
    int r;

    if (
        (flags & HN_DECIMAL) != 0 && i > 0 && mag < 10U
        && len > strlen(suf) + strlen(eff_sep) + (size_t)neg + strlen(pfx) + 3U
    ) {
        uint64_t tenths = (rem * 10U + divisor / 2U) / divisor;

        if (tenths >= 10U) {
            ++mag;
            tenths = 0U;
        }
        if (mag < 10U) {
            r = snprintf(
                buf, len, "%s%llu.%llu%s%s%s",
                neg ? "-" : "",
                (unsigned long long)mag,
                (unsigned long long)tenths,
                eff_sep, pfx, suf
            );
            return (r >= 0 && (size_t)r < len) ? r : -1;
        }
    } else if (i > 0 && rem * 2U >= divisor) {
        ++mag;
        if (scale == HN_AUTOSCALE && mag >= max_val && i < maxscale) {
            rem = mag % divisor;
            mag /= divisor;
            ++i;
            pfx = prefixes[i];
            eff_sep = (pfx[0] != '\0' || suf[0] != '\0') ? sep : "";
            if (
                (flags & HN_DECIMAL) != 0 && mag < 10U
                && len > strlen(suf) + strlen(eff_sep) + (size_t)neg + strlen(pfx) + 3U
            ) {
                uint64_t tenths = (rem * 10U + divisor / 2U) / divisor;

                if (tenths >= 10U) {
                    ++mag;
                    tenths = 0U;
                }
                if (mag < 10U) {
                    r = snprintf(
                        buf, len, "%s%llu.%llu%s%s%s",
                        neg ? "-" : "",
                        (unsigned long long)mag,
                        (unsigned long long)tenths,
                        eff_sep, pfx, suf
                    );
                    return (r >= 0 && (size_t)r < len) ? r : -1;
                }
            } else if (rem * 2U >= divisor) {
                ++mag;
            }
        }
    }
    r = snprintf(
        buf, len, "%s%llu%s%s%s",
        neg ? "-" : "",
        (unsigned long long)mag,
        eff_sep, pfx, suf
    );
    return (r >= 0 && (size_t)r < len) ? r : -1;
}

static int bsd_parse_suf_factor(const char **pp, long long *out)
{
    const char *p = *pp;
    char *end = NULL;
    long long v;
    long long mult = 1;

    errno = 0;
    v = strtoll(p, &end, 0);
    if (end == p || errno == ERANGE) {
        return -1;
    }
    p = end;
    switch (*p) {
    case 'b': case 'B': mult = 512LL; ++p; break;
    case 'k': case 'K': mult = 1024LL; ++p; break;
    case 'm': case 'M': mult = 1024LL * 1024LL; ++p; break;
    case 'g': case 'G': mult = 1024LL * 1024LL * 1024LL; ++p; break;
    case 't': case 'T': mult = 1024LL * 1024LL * 1024LL * 1024LL; ++p; break;
    case 'w': case 'W': mult = (long long)sizeof(int); ++p; break;
    default: break;
    }
    if (mult != 1 && __builtin_mul_overflow(v, mult, &v)) {
        return -1;
    }
    *pp = p;
    *out = v;
    return 0;
}

long long strsuftollx(
    const char *desc,
    const char *val,
    long long min,
    long long max,
    char *ebuf,
    size_t ebuflen
)
{
    const char *p = val;
    long long acc = 0;
    long long factor = 0;

    if (ebuf != NULL && ebuflen > 0U) {
        ebuf[0] = '\0';
    }
    if (val == NULL || val[0] == '\0') {
        if (ebuf != NULL && ebuflen > 0U) {
            (void)snprintf(ebuf, ebuflen, "%s: empty number", desc ? desc : "value");
        }
        return 0;
    }
    if (bsd_parse_suf_factor(&p, &acc) != 0) {
        if (ebuf != NULL && ebuflen > 0U) {
            (void)snprintf(ebuf, ebuflen, "%s '%s': invalid number", desc ? desc : "value", val);
        }
        return 0;
    }
    while (*p == 'x' || *p == 'X' || *p == '*') {
        ++p;
        if (bsd_parse_suf_factor(&p, &factor) != 0) {
            if (ebuf != NULL && ebuflen > 0U) {
                (void)snprintf(ebuf, ebuflen, "%s '%s': invalid product", desc ? desc : "value", val);
            }
            return 0;
        }
        long long prod = 0;

        if (__builtin_mul_overflow(acc, factor, &prod)) {
            if (ebuf != NULL && ebuflen > 0U) {
                (void)snprintf(ebuf, ebuflen, "%s '%s': overflow", desc ? desc : "value", val);
            }
            return 0;
        }
        acc = prod;
    }
    if (*p != '\0') {
        if (ebuf != NULL && ebuflen > 0U) {
            (void)snprintf(ebuf, ebuflen, "%s '%s': trailing '%s'", desc ? desc : "value", val, p);
        }
        return 0;
    }
    if (acc < min || acc > max) {
        if (ebuf != NULL && ebuflen > 0U) {
            (void)snprintf(
                ebuf, ebuflen, "%s '%s': out of range [%lld, %lld]",
                desc ? desc : "value", val, min, max
            );
        }
        return 0;
    }
    return acc;
}

long long strsuftoll(const char *desc, const char *val, long long min, long long max)
{
    char ebuf[128];
    long long v = strsuftollx(desc, val, min, max, ebuf, sizeof(ebuf));

    if (ebuf[0] != '\0') {
        errx(1, "%s", ebuf);
    }
    return v;
}

char *flags_to_string(unsigned long flags, const char *def)
{
    const char *s = (flags == 0UL && def != NULL) ? def : "";

    return strdup(s);
}

int string_to_flags(char **stringp, unsigned long *setp, unsigned long *clrp)
{
    if (setp != NULL) {
        *setp = 0UL;
    }
    if (clrp != NULL) {
        *clrp = 0UL;
    }
    if (stringp == NULL || *stringp == NULL || **stringp == '\0') {
        return 0;
    }
    if (strcmp(*stringp, "none") == 0) {
        return 0;
    }
    return 1;
}

int raise_default_signal(int sig)
{
    struct sigaction sa;
    sigset_t mask;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    (void)sigemptyset(&sa.sa_mask);
    if (sigaction(sig, &sa, NULL) != 0) {
        return -1;
    }
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, sig);
    (void)sigprocmask(SIG_UNBLOCK, &mask, NULL);
    return raise(sig);
}

static bool bsd_read_uint(const char **pp, size_t digits, int *out)
{
    int v = 0;

    for (size_t i = 0U; i < digits; ++i) {
        unsigned char c = (unsigned char)(*pp)[i];

        if (!isdigit(c)) {
            return false;
        }
        v = v * 10 + (int)(c - '0');
    }
    *pp += digits;
    *out = v;
    return true;
}

time_t parsedate(const char *datestr, const time_t *timep, const int *tzoff)
{
    time_t base = (timep != NULL) ? *timep : time(NULL);
    const char *p;

    (void)tzoff;
    if (datestr == NULL) {
        errno = EINVAL;
        return (time_t)-1;
    }
    p = datestr;
    while (*p != '\0' && isspace((unsigned char)*p)) {
        ++p;
    }
    if (*p == '@') {
        char *end = NULL;
        long long sec;

        errno = 0;
        sec = strtoll(p + 1, &end, 10);
        if (end != p + 1 && *end == '\0' && errno == 0) {
            return (time_t)sec;
        }
    }
    if (strcmp(p, "now") == 0 || strcmp(p, "today") == 0) {
        return base;
    }
    if (strcmp(p, "yesterday") == 0) {
        return base - (time_t)86400;
    }
    if (strcmp(p, "tomorrow") == 0) {
        return base + (time_t)86400;
    }
    /* ISO-8601 YYYY-MM-DD[T| HH:MM[:SS]] */
    if (strlen(p) >= 10U && p[4] == '-' && p[7] == '-') {
        struct tm tm;
        const char *q = p;
        int y = 0, mo = 0, d = 0, hh = 0, mm = 0, ss = 0;

        memset(&tm, 0, sizeof(tm));
        if (bsd_read_uint(&q, 4U, &y) && *q++ == '-'
            && bsd_read_uint(&q, 2U, &mo) && *q++ == '-'
            && bsd_read_uint(&q, 2U, &d)) {
            if (*q == 'T' || *q == 't' || *q == ' ') {
                ++q;
                if (!bsd_read_uint(&q, 2U, &hh) || *q++ != ':' || !bsd_read_uint(&q, 2U, &mm)) {
                    errno = EINVAL;
                    return (time_t)-1;
                }
                if (*q == ':') {
                    ++q;
                    if (!bsd_read_uint(&q, 2U, &ss)) {
                        errno = EINVAL;
                        return (time_t)-1;
                    }
                }
            }
            tm.tm_year = y - 1900;
            tm.tm_mon = mo - 1;
            tm.tm_mday = d;
            tm.tm_hour = hh;
            tm.tm_min = mm;
            tm.tm_sec = ss;
            tm.tm_isdst = -1;
            return mktime(&tm);
        }
    }
    /* Relative +/-N sec|min|hour|day|week */
    {
        char *end = NULL;
        long long delta;

        errno = 0;
        delta = strtoll(p, &end, 10);
        if (end != p && errno != ERANGE) {
            long long unit = 0;

            while (*end != '\0' && isspace((unsigned char)*end)) {
                ++end;
            }
            if (strncmp(end, "sec", 3U) == 0) {
                unit = 1LL;
            } else if (strncmp(end, "min", 3U) == 0) {
                unit = 60LL;
            } else if (strncmp(end, "hour", 4U) == 0) {
                unit = 3600LL;
            } else if (strncmp(end, "day", 3U) == 0) {
                unit = 86400LL;
            } else if (strncmp(end, "week", 4U) == 0) {
                unit = 604800LL;
            }
            if (unit != 0) {
                long long off_sec = 0;
                long long total = 0;

                if (
                    __builtin_mul_overflow(delta, unit, &off_sec)
                    || __builtin_add_overflow((long long)base, off_sec, &total)
                ) {
                    errno = EOVERFLOW;
                    return (time_t)-1;
                }
                return (time_t)total;
            }
        }
    }
    errno = EINVAL;
    return (time_t)-1;
}

wchar_t *fgetwln(FILE *restrict stream, size_t *restrict len)
{
    static wchar_t *wbuf = NULL;
    static size_t wcap = 0U;
    size_t n = 0U;
    wint_t wc;

    if (stream == NULL || len == NULL) {
        errno = EINVAL;
        return NULL;
    }
    for (;;) {
        wc = fgetwc(stream);
        if (wc == WEOF) {
            if (n == 0U || ferror(stream)) {
                *len = 0U;
                return NULL;
            }
            break;
        }
        if (n >= wcap) {
            size_t ncap = (wcap == 0U) ? 128U : (wcap * 2U);
            wchar_t *nb = (wchar_t *)realloc(wbuf, ncap * sizeof(wchar_t));

            if (nb == NULL) {
                *len = 0U;
                return NULL;
            }
            wbuf = nb;
            wcap = ncap;
        }
        wbuf[n++] = (wchar_t)wc;
        if (wc == L'\n') {
            break;
        }
    }
    *len = n;
    return wbuf;
}

int issetugid(void)
{
    return (getuid() != geteuid() || getgid() != getegid()) ? 1 : 0;
}

int extattr_copy_fd(int from_fd, int to_fd, int namespace)
{
    (void)from_fd;
    (void)to_fd;
    (void)namespace;
    return 0;
}

int extattr_copy_file(const char *from, const char *to, int namespace)
{
    (void)from;
    (void)to;
    (void)namespace;
    return 0;
}

int extattr_copy_link(const char *from, const char *to, int namespace)
{
    (void)from;
    (void)to;
    (void)namespace;
    return 0;
}

int fcpxattr(int from_fd, int to_fd)
{
    (void)from_fd;
    (void)to_fd;
    return 0;
}

void syslogp(int priority, const char *msgid, const char *sdfmt, const char *message, ...)
{
    va_list ap;

    (void)msgid;
    (void)sdfmt;
    if (message == NULL) {
        return;
    }
    va_start(ap, message);
#ifdef MICROS_BSD_HOST_TEST
    {
        char buf[512];

        (void)vsnprintf(buf, sizeof(buf), message, ap);
        syslog(priority, "%s", buf);
    }
#else
    vsyslog(priority, message, ap);
#endif
    va_end(ap);
}

int cpxattr(const char *from, const char *to)
{
    (void)from;
    (void)to;
    return 0;
}

int lcpxattr(const char *from, const char *to)
{
    (void)from;
    (void)to;
    return 0;
}

void logwtmp(const char *line, const char *name, const char *host)
{
    (void)line;
    (void)name;
    (void)host;
}

char *devname(dev_t dev, mode_t type)
{
    static char buf[32];

    (void)type;
    if (dev == (dev_t)0) {
        return NULL;
    }
    (void)snprintf(
        buf, sizeof(buf), "%u,%u",
        (unsigned)((dev >> 8) & 0xffU),
        (unsigned)(dev & 0xffU)
    );
    return buf;
}

int snprintf_ss(char *restrict s, size_t n, const char *restrict fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vsnprintf(s, n, fmt, ap);
    va_end(ap);
    return r;
}

int fchroot(int fd)
{
    (void)fd;
    errno = ENOSYS;
    return -1;
}

char *strpct(
    char *buf,
    size_t bufsiz,
    uintmax_t numerator,
    uintmax_t denominator,
    size_t digits
)
{
    uintmax_t scale = 1U;
    uintmax_t scaled;

    if (buf == NULL || bufsiz == 0U) {
        return buf;
    }
    if (denominator == 0U) {
        (void)snprintf(buf, bufsiz, "100");
        return buf;
    }
    if (digits > 6U) {
        digits = 6U;
    }
    for (size_t i = 0U; i < digits; ++i) {
        scale *= 10U;
    }
    /* Compute round(numerator * 100 * scale / denominator) without overflow. */
    {
        uintmax_t mult = 100U * scale;
        uintmax_t q = numerator / denominator;
        uintmax_t r = numerator % denominator;
        uintmax_t frac = (r <= (UINTMAX_MAX - denominator / 2U) / mult)
            ? ((r * mult + denominator / 2U) / denominator)
            : ((r / (denominator / mult + 1U)));

        scaled = q * mult + frac;
    }
    if (digits == 0U) {
        (void)snprintf(buf, bufsiz, "%llu", (unsigned long long)scaled);
    } else {
        (void)snprintf(
            buf, bufsiz, "%llu.%0*llu",
            (unsigned long long)(scaled / scale),
            (int)digits,
            (unsigned long long)(scaled % scale)
        );
    }
    return buf;
}

char *strspct(
    char *buf,
    size_t bufsiz,
    intmax_t numerator,
    intmax_t denominator,
    size_t digits
)
{
    int neg = 0;
    uintmax_t un;
    uintmax_t ud;

    if (buf == NULL || bufsiz == 0U) {
        return buf;
    }
    if (numerator < 0) {
        neg = !neg;
        un = (uintmax_t)(-(numerator + 1)) + 1U;
    } else {
        un = (uintmax_t)numerator;
    }
    if (denominator < 0) {
        neg = !neg;
        ud = (uintmax_t)(-(denominator + 1)) + 1U;
    } else {
        ud = (uintmax_t)denominator;
    }
    if (neg && un != 0U) {
        buf[0] = '-';
        if (bufsiz > 1U) {
            (void)strpct(buf + 1, bufsiz - 1U, un, ud, digits);
        } else {
            buf[0] = '\0';
        }
        return buf;
    }
    return strpct(buf, bufsiz, un, ud, digits);
}

#ifndef MICROS_BSD_HOST_TEST
int madvise(void *addr, size_t length, int advice)
{
    (void)addr;
    (void)length;
    (void)advice;
    return 0;
}

int getpagesize(void)
{
    long ps = sysconf(_SC_PAGESIZE);

    return (ps > 0L) ? (int)ps : 4096;
}

int mknod(const char *path, mode_t mode, dev_t dev)
{
    (void)dev;
    if (S_ISFIFO(mode)) {
        return mkfifo(path, mode & 07777U);
    }
    errno = EPERM;
    return -1;
}

int settimeofday(const struct timeval *tv, const void *tz)
{
    struct timespec ts;

    (void)tz;
    if (tv == NULL) {
        return 0;
    }
    if (tv->tv_usec < 0 || tv->tv_usec >= 1000000L) {
        errno = EINVAL;
        return -1;
    }
    ts.tv_sec = tv->tv_sec;
    ts.tv_nsec = (long)tv->tv_usec * 1000L;
    return clock_settime(CLOCK_REALTIME, &ts);
}

int adjtime(const struct timeval *delta, struct timeval *olddelta)
{
    if (olddelta != NULL) {
        olddelta->tv_sec = 0;
        olddelta->tv_usec = 0;
    }
    if (delta == NULL) {
        return 0;
    }
    struct timespec now;

    if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
        return -1;
    }
    now.tv_sec += delta->tv_sec;
    now.tv_nsec += (long)delta->tv_usec * 1000L;
    if (now.tv_nsec >= 1000000000L) {
        now.tv_sec += 1;
        now.tv_nsec -= 1000000000L;
    } else if (now.tv_nsec < 0) {
        now.tv_sec -= 1;
        now.tv_nsec += 1000000000L;
    }
    return clock_settime(CLOCK_REALTIME, &now);
}

struct __micros_tz {
    char name[64];
};

timezone_t tzalloc(const char *name)
{
    struct __micros_tz *tz = (struct __micros_tz *)calloc(1U, sizeof(*tz));

    if (tz == NULL) {
        return NULL;
    }
    if (name != NULL) {
        (void)snprintf(tz->name, sizeof(tz->name), "%s", name);
    }
    return tz;
}

void tzfree(timezone_t tz)
{
    free(tz);
}

struct tm *localtime_rz(
    const timezone_t tz,
    const time_t *restrict timer,
    struct tm *restrict result
)
{
    if (tz != NULL && (strcmp(tz->name, "UTC") == 0 || strcmp(tz->name, "GMT") == 0)) {
        return gmtime_r(timer, result);
    }
    return localtime_r(timer, result);
}

size_t strftime_z(
    const timezone_t tz,
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr
)
{
    (void)tz;
    return strftime(s, maxsize, format, timeptr);
}
int getpwent_r(
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    struct passwd *pw;
    size_t pos = 0U;
    const char *fields[5];
    char **dsts[5];

    if (pwd == NULL || buffer == NULL || result == NULL) {
        return EINVAL;
    }
    *result = NULL;
    pw = getpwent();
    if (pw == NULL) {
        return ENOENT;
    }
    *pwd = *pw;
    fields[0] = pw->pw_name ? pw->pw_name : "";
    fields[1] = pw->pw_passwd ? pw->pw_passwd : "";
    fields[2] = pw->pw_gecos ? pw->pw_gecos : "";
    fields[3] = pw->pw_dir ? pw->pw_dir : "";
    fields[4] = pw->pw_shell ? pw->pw_shell : "";
    dsts[0] = &pwd->pw_name;
    dsts[1] = &pwd->pw_passwd;
    dsts[2] = &pwd->pw_gecos;
    dsts[3] = &pwd->pw_dir;
    dsts[4] = &pwd->pw_shell;
    for (size_t i = 0U; i < 5U; ++i) {
        size_t need = strlen(fields[i]) + 1U;

        if (pos + need > bufsize) {
            return ERANGE;
        }
        memcpy(buffer + pos, fields[i], need);
        *dsts[i] = buffer + pos;
        pos += need;
    }
    *result = pwd;
    return 0;
}

int chflags(const char *path, unsigned long flags)
{
    (void)path;
    if (flags == 0UL) {
        return 0;
    }
    errno = ENOTSUP;
    return -1;
}

int lchflags(const char *path, unsigned long flags)
{
    (void)path;
    if (flags == 0UL) {
        return 0;
    }
    errno = ENOTSUP;
    return -1;
}

int fchflags(int fd, unsigned long flags)
{
    (void)fd;
    if (flags == 0UL) {
        return 0;
    }
    errno = ENOTSUP;
    return -1;
}

int utimens(const char *path, const struct timespec times[2])
{
    return utimensat(AT_FDCWD, path, times, 0);
}

int lutimens(const char *path, const struct timespec times[2])
{
    return utimensat(AT_FDCWD, path, times, AT_SYMLINK_NOFOLLOW);
}

static bool bsd_tv2ts(const struct timeval tv[2], struct timespec ts[2])
{
    for (int i = 0; i < 2; ++i) {
        if (tv[i].tv_usec < 0 || tv[i].tv_usec >= 1000000L) {
            errno = EINVAL;
            return false;
        }
        ts[i].tv_sec = tv[i].tv_sec;
        ts[i].tv_nsec = (long)tv[i].tv_usec * 1000L;
    }
    return true;
}

int futimes(int fd, const struct timeval times[2])
{
    struct timespec ts[2];

    if (times == NULL) {
        return futimens(fd, NULL);
    }
    if (!bsd_tv2ts(times, ts)) {
        return -1;
    }
    return futimens(fd, ts);
}

int lutimes(const char *path, const struct timeval times[2])
{
    struct timespec ts[2];

    if (times == NULL) {
        return utimensat(AT_FDCWD, path, NULL, AT_SYMLINK_NOFOLLOW);
    }
    if (!bsd_tv2ts(times, ts)) {
        return -1;
    }
    return utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
}

int cfsetspeed(struct termios *attributes, speed_t speed)
{
    if (cfsetispeed(attributes, speed) != 0) {
        return -1;
    }
    return cfsetospeed(attributes, speed);
}

int getmntinfo(struct statvfs **mntbufp, int flags)
{
    static struct statvfs mnt_arr[16];
    char line[256];
    FILE *fp;
    int count = 0;

    (void)flags;
    if (mntbufp == NULL) {
        errno = EINVAL;
        return 0;
    }
    fp = fopen("/proc/mounts", "r");
    if (fp == NULL) {
        if (statvfs("/", &mnt_arr[0]) == 0) {
            *mntbufp = mnt_arr;
            return 1;
        }
        return 0;
    }
    while (count < 16 && fgets(line, (int)sizeof(line), fp) != NULL) {
        char *p = line;
        char *src;
        char *mp;
        char *fstype;

        src = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) { ++p; }
        if (*p == '\0') { continue; }
        *p++ = '\0';
        while (*p != '\0' && isspace((unsigned char)*p)) { ++p; }
        mp = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) { ++p; }
        if (*p == '\0') { continue; }
        *p++ = '\0';
        while (*p != '\0' && isspace((unsigned char)*p)) { ++p; }
        fstype = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) { ++p; }
        *p = '\0';
        if (mp[0] == '\0' || statvfs(mp, &mnt_arr[count]) != 0) {
            continue;
        }
        (void)snprintf(mnt_arr[count].f_mntfromname, sizeof(mnt_arr[count].f_mntfromname), "%s", src);
        (void)snprintf(mnt_arr[count].f_mntonname, sizeof(mnt_arr[count].f_mntonname), "%s", mp);
        (void)snprintf(mnt_arr[count].f_fstypename, sizeof(mnt_arr[count].f_fstypename), "%s", fstype);
        ++count;
    }
    (void)fclose(fp);
    *mntbufp = mnt_arr;
    return count;
}
#endif
