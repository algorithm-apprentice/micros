#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/err.h"
#include "include/bsd/sys/sysctl.h"
#include "include/bsd/util.h"
extern const char *const sys_signame[];
int signalnumber(const char *name);
const char *signalname(int sig);
int signalnext(int sig);
void setproctitle(const char *fmt, ...);
#else
#include <err.h>
#include <sys/sysctl.h>
#include <util.h>
#endif

static void (*bsd_efunc)(int, const char *, ...) = err;

void (*esetfunc(void (*efunc)(int, const char *, ...)))(int, const char *, ...)
{
    void (*prev)(int, const char *, ...) = bsd_efunc;

    bsd_efunc = (efunc != NULL) ? efunc : err;
    return prev;
}

void *emalloc(size_t n)
{
    void *p = malloc(n != 0U ? n : 1U);

    if (p == NULL) {
        bsd_efunc(1, "cannot allocate %zu bytes", n);
    }
    return p;
}

void *ecalloc(size_t nmemb, size_t size)
{
    size_t n = nmemb;
    size_t s = size;

    if (n == 0U || s == 0U) {
        n = 1U;
        s = 1U;
    }
    void *p = calloc(n, s);

    if (p == NULL) {
        bsd_efunc(1, "cannot allocate %zu * %zu bytes", nmemb, size);
    }
    return p;
}

void *erealloc(void *ptr, size_t n)
{
    void *p = realloc(ptr, n != 0U ? n : 1U);

    if (p == NULL) {
        bsd_efunc(1, "cannot allocate %zu bytes", n);
    }
    return p;
}

char *estrdup(const char *s)
{
    char *p = strdup(s);

    if (p == NULL) {
        bsd_efunc(1, "cannot copy string");
    }
    return p;
}

char *estrndup(const char *s, size_t n)
{
    char *p = strndup(s, n);

    if (p == NULL) {
        bsd_efunc(1, "cannot copy string");
    }
    return p;
}

FILE *efopen(const char *path, const char *mode)
{
    FILE *fp = fopen(path, mode);

    if (fp == NULL) {
        bsd_efunc(1, "cannot open `%s'", path);
    }
    return fp;
}

const char *const sys_signame[64] = {
    [0] = "Signal 0",
    [SIGHUP] = "HUP",
    [SIGINT] = "INT",
    [SIGQUIT] = "QUIT",
    [SIGILL] = "ILL",
    [SIGTRAP] = "TRAP",
    [SIGABRT] = "ABRT",
    [SIGBUS] = "BUS",
    [SIGFPE] = "FPE",
    [SIGKILL] = "KILL",
    [SIGUSR1] = "USR1",
    [SIGSEGV] = "SEGV",
    [SIGUSR2] = "USR2",
    [SIGPIPE] = "PIPE",
    [SIGALRM] = "ALRM",
    [SIGTERM] = "TERM",
    [SIGCHLD] = "CHLD",
    [SIGCONT] = "CONT",
    [SIGSTOP] = "STOP",
    [SIGTSTP] = "TSTP",
    [SIGTTIN] = "TTIN",
    [SIGTTOU] = "TTOU",
    [SIGURG] = "URG",
    [SIGXCPU] = "XCPU",
    [SIGXFSZ] = "XFSZ",
    [SIGVTALRM] = "VTALRM",
    [SIGPROF] = "PROF",
    [SIGWINCH] = "WINCH",
    [SIGSYS] = "SYS",
    [32] = "RTMIN",
    [33] = "RTMIN+1",
    [34] = "RTMIN+2",
    [35] = "RTMIN+3",
    [36] = "RTMIN+4",
    [37] = "RTMIN+5",
    [38] = "RTMIN+6",
    [39] = "RTMIN+7",
    [40] = "RTMIN+8",
    [41] = "RTMIN+9",
    [42] = "RTMIN+10",
    [43] = "RTMIN+11",
    [44] = "RTMIN+12",
    [45] = "RTMIN+13",
    [46] = "RTMIN+14",
    [47] = "RTMIN+15",
    [48] = "RTMAX-15",
    [49] = "RTMAX-14",
    [50] = "RTMAX-13",
    [51] = "RTMAX-12",
    [52] = "RTMAX-11",
    [53] = "RTMAX-10",
    [54] = "RTMAX-9",
    [55] = "RTMAX-8",
    [56] = "RTMAX-7",
    [57] = "RTMAX-6",
    [58] = "RTMAX-5",
    [59] = "RTMAX-4",
    [60] = "RTMAX-3",
    [61] = "RTMAX-2",
    [62] = "RTMAX-1",
    [63] = "RTMAX",
};

static bool bsd_streq_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

const char *signalname(int sig)
{
    if (sig <= 0 || sig >= 64) {
        return NULL;
    }
    return sys_signame[sig];
}

int signalnext(int sig)
{
    if (sig < 0 || sig >= 64) {
        errno = EINVAL;
        return -1;
    }
    if (sig > 0 && sys_signame[sig] == NULL) {
        errno = EINVAL;
        return -1;
    }
    for (int i = sig + 1; i < 64; ++i) {
        if (sys_signame[i] != NULL) {
            return i;
        }
    }
    return 0;
}

int signalnumber(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return 0;
    }
    if (
        (name[0] == 'S' || name[0] == 's')
        && (name[1] == 'I' || name[1] == 'i')
        && (name[2] == 'G' || name[2] == 'g')
    ) {
        name += 3;
    }
    if (bsd_streq_ci(name, "IOT")) {
        return SIGABRT;
    }
    if (bsd_streq_ci(name, "CLD")) {
        return SIGCHLD;
    }
    for (int i = 1; i < 64; ++i) {
        if (sys_signame[i] != NULL && bsd_streq_ci(name, sys_signame[i])) {
            return i;
        }
    }
    return 0;
}

int sysctl(
    const int *name,
    unsigned int namelen,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
)
{
    static const char k_cs_path[] = "/usr/bin:/bin:/usr/sbin:/sbin";

    if (name == NULL || namelen == 0U) {
        errno = EINVAL;
        return -1;
    }
    if (newp != NULL || newlen != 0U) {
        errno = EPERM;
        return -1;
    }
    if (namelen == 2U && name[0] == CTL_USER && name[1] == USER_CS_PATH) {
        size_t need = sizeof(k_cs_path);

        if (oldlenp == NULL) {
            errno = EINVAL;
            return -1;
        }
        if (oldp == NULL) {
            *oldlenp = need;
            return 0;
        }
        if (*oldlenp < need) {
            *oldlenp = need;
            errno = ENOMEM;
            return -1;
        }
        memcpy(oldp, k_cs_path, need);
        *oldlenp = need;
        return 0;
    }
    errno = ENOSYS;
    return -1;
}

void setproctitle(const char *fmt, ...)
{
    (void)fmt;
}
