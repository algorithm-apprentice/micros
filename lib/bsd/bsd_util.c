#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/err.h"
#include "include/bsd/sys/sysctl.h"
#include "include/bsd/util.h"
extern const char *const sys_signame[];
int signalnumber(const char *name);
const char *signalname(int sig);
int signalnext(int sig);
void setproctitle(const char *fmt, ...);
int lchmod(const char *path, mode_t mode);
int undelete(const char *path);
void strmode(mode_t mode, char *bp);
int reallocarr(void *ptrp, size_t number, size_t size);
void setbuffer(FILE *stream, char *buf, size_t size);
const char *user_from_uid(uid_t uid, int nouser);
const char *group_from_gid(gid_t gid, int nogroup);
int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups);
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
#ifdef SIGINFO
    [SIGINFO] = "INFO",
#endif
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

static int bsd_sysctl_string(
    const char *str,
    size_t need,
    void *oldp,
    size_t *oldlenp
)
{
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
    memcpy(oldp, str, need);
    *oldlenp = need;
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
    static const char k_arch[] = "riscv64";

    if (name == NULL || namelen == 0U) {
        errno = EINVAL;
        return -1;
    }
    if (newp != NULL || newlen != 0U) {
        errno = EPERM;
        return -1;
    }
    if (namelen == 2U && name[0] == CTL_USER && name[1] == USER_CS_PATH) {
        return bsd_sysctl_string(k_cs_path, sizeof(k_cs_path), oldp, oldlenp);
    }
    if (namelen == 2U && name[0] == CTL_HW && name[1] == HW_MACHINE_ARCH) {
        return bsd_sysctl_string(k_arch, sizeof(k_arch), oldp, oldlenp);
    }
    errno = ENOSYS;
    return -1;
}

void setproctitle(const char *fmt, ...)
{
    (void)fmt;
}

int lchmod(const char *path, mode_t mode)
{
#ifndef MICROS_BSD_HOST_TEST
    return fchmodat(AT_FDCWD, path, mode, AT_SYMLINK_NOFOLLOW);
#else
    struct stat st;

    if (lstat(path, &st) != 0) {
        return -1;
    }
    if (S_ISLNK(st.st_mode)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    return chmod(path, mode);
#endif
}

int undelete(const char *path)
{
    (void)path;
    errno = ENOTSUP;
    return -1;
}

void strmode(mode_t mode, char *bp)
{
    switch (mode & S_IFMT) {
    case S_IFDIR:
        *bp++ = 'd';
        break;
    case S_IFCHR:
        *bp++ = 'c';
        break;
    case S_IFBLK:
        *bp++ = 'b';
        break;
    case S_IFREG:
        *bp++ = '-';
        break;
    case S_IFLNK:
        *bp++ = 'l';
        break;
    case S_IFSOCK:
        *bp++ = 's';
        break;
    case S_IFIFO:
        *bp++ = 'p';
        break;
#ifdef S_IFWHT
    case S_IFWHT:
        *bp++ = 'w';
        break;
#endif
    default:
        *bp++ = '?';
        break;
    }
    *bp++ = (mode & S_IRUSR) != 0U ? 'r' : '-';
    *bp++ = (mode & S_IWUSR) != 0U ? 'w' : '-';
    switch (mode & (S_IXUSR | S_ISUID)) {
    case 0:
        *bp++ = '-';
        break;
    case S_IXUSR:
        *bp++ = 'x';
        break;
    case S_ISUID:
        *bp++ = 'S';
        break;
    default:
        *bp++ = 's';
        break;
    }
    *bp++ = (mode & S_IRGRP) != 0U ? 'r' : '-';
    *bp++ = (mode & S_IWGRP) != 0U ? 'w' : '-';
    switch (mode & (S_IXGRP | S_ISGID)) {
    case 0:
        *bp++ = '-';
        break;
    case S_IXGRP:
        *bp++ = 'x';
        break;
    case S_ISGID:
        *bp++ = 'S';
        break;
    default:
        *bp++ = 's';
        break;
    }
    *bp++ = (mode & S_IROTH) != 0U ? 'r' : '-';
    *bp++ = (mode & S_IWOTH) != 0U ? 'w' : '-';
    switch (mode & (S_IXOTH | S_ISVTX)) {
    case 0:
        *bp++ = '-';
        break;
    case S_IXOTH:
        *bp++ = 'x';
        break;
    case S_ISVTX:
        *bp++ = 'T';
        break;
    default:
        *bp++ = 't';
        break;
    }
    *bp++ = ' ';
    *bp = '\0';
}

int reallocarr(void *ptrp, size_t number, size_t size)
{
    int saved_errno = errno;
    void *optr;
    void *nptr;

    if (ptrp == NULL) {
        return EINVAL;
    }
    memcpy(&optr, ptrp, sizeof(optr));
    if (number == 0U || size == 0U) {
        free(optr);
        optr = NULL;
        memcpy(ptrp, &optr, sizeof(optr));
        errno = saved_errno;
        return 0;
    }
    if (size > SIZE_MAX / number) {
        errno = saved_errno;
        return EOVERFLOW;
    }
    errno = 0;
    nptr = realloc(optr, number * size);
    if (nptr == NULL) {
        int err_val = (errno != 0) ? errno : ENOMEM;

        errno = saved_errno;
        return err_val;
    }
    memcpy(ptrp, &nptr, sizeof(nptr));
    errno = saved_errno;
    return 0;
}

void setbuffer(FILE *stream, char *buf, size_t size)
{
    (void)setvbuf(stream, buf, (buf != NULL) ? _IOFBF : _IONBF, (buf != NULL) ? size : 0U);
}

#ifndef MICROS_BSD_HOST_TEST
double strtod_l(const char *restrict nptr, char **restrict endptr, locale_t loc)
{
    (void)loc;
    return strtod(nptr, endptr);
}
#endif

const char *user_from_uid(uid_t uid, int nouser)
{
    static char buf[32];
    struct passwd *pw = getpwuid(uid);

    if (pw != NULL && pw->pw_name != NULL) {
        return pw->pw_name;
    }
    if (nouser != 0) {
        return NULL;
    }
    (void)snprintf(buf, sizeof(buf), "%lu", (unsigned long)uid);
    return buf;
}

const char *group_from_gid(gid_t gid, int nogroup)
{
    static char buf[32];
    struct group *gr = getgrgid(gid);

    if (gr != NULL && gr->gr_name != NULL) {
        return gr->gr_name;
    }
    if (nogroup != 0) {
        return NULL;
    }
    (void)snprintf(buf, sizeof(buf), "%lu", (unsigned long)gid);
    return buf;
}

int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups)
{
    int max_groups;
    int count = 0;
    struct group *gr;

    if (ngroups == NULL || *ngroups < 0 || (groups == NULL && *ngroups > 0)) {
        return -1;
    }
    max_groups = *ngroups;
    if (count < max_groups) {
        groups[count] = group;
    }
    ++count;

    if (user != NULL && user[0] != '\0') {
        setgrent();
        while ((gr = getgrent()) != NULL) {
            if (gr->gr_gid == group || gr->gr_mem == NULL) {
                continue;
            }
            bool member = false;
            for (size_t i = 0U; gr->gr_mem[i] != NULL; ++i) {
                if (strcmp(gr->gr_mem[i], user) == 0) {
                    member = true;
                    break;
                }
            }
            if (!member) {
                continue;
            }
            bool dup = false;
            int stored = (count < max_groups) ? count : max_groups;
            for (int j = 0; j < stored; ++j) {
                if (groups[j] == gr->gr_gid) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            if (count < max_groups) {
                groups[count] = gr->gr_gid;
            }
            ++count;
        }
        endgrent();
    }

    *ngroups = count;
    return (count <= max_groups) ? 0 : -1;
}
