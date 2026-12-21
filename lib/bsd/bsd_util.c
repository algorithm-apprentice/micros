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
#else
#include <err.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <util.h>
#include "micros/mib.h"
#endif

#ifdef MICROS_BSD_HOST_TEST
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

static int bsd_sysctl_bytes(
    const void *src,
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
    memcpy(oldp, src, need);
    *oldlenp = need;
    return 0;
}

#ifndef MICROS_BSD_HOST_TEST
static int bsd_mib_connect(void)
{
    struct sockaddr_un sun;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, MIB_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool bsd_mib_io(int fd, void *buf, size_t len, bool do_write)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0U;

    while (done < len) {
        ssize_t n = do_write
            ? send(fd, p + done, len - done, MSG_NOSIGNAL)
            : recv(fd, p + done, len - done, 0);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static int bsd_mib_rpc(const struct mib_req *req, struct mib_resp *resp)
{
    int fd = bsd_mib_connect();

    if (fd < 0) {
        return 1;
    }
    if (
        !bsd_mib_io(fd, (void *)(uintptr_t)req, sizeof(*req), true)
        || !bsd_mib_io(fd, resp, sizeof(*resp), false)
        || resp->magic != MIB_PROTO_MAGIC
        || resp->version != MIB_PROTO_VERSION
        || resp->val_len > MIB_VAL_MAX
        || resp->oid_len > MIB_MAX_OID_LEN
    ) {
        (void)close(fd);
        errno = EIO;
        return -1;
    }
    (void)close(fd);
    if (resp->status != MIB_OK) {
        errno = resp->status < 0 ? -resp->status : EINVAL;
        return -1;
    }
    return 0;
}

static int bsd_mib_do_query(
    struct mib_req *req,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
)
{
    struct mib_resp resp;
    int r;

    if (newlen > MIB_VAL_MAX) {
        errno = EINVAL;
        return -1;
    }
    req->magic = MIB_PROTO_MAGIC;
    req->version = MIB_PROTO_VERSION;
    if (newp != NULL) {
        memcpy(req->val, newp, newlen);
        req->val_len = (uint32_t)newlen;
    }
    r = bsd_mib_rpc(req, &resp);
    if (r != 0) {
        return r;
    }
    return oldlenp != NULL ? bsd_sysctl_bytes(resp.val, resp.val_len, oldp, oldlenp) : 0;
}
#endif

static int bsd_sysctl_fallback_oid(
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
    static const char k_os[] = "micros";
    static const char k_rel[] = "0.1.0";
    int32_t pagesz = 4096;

    if (newp != NULL || newlen != 0U) {
        errno = EPERM;
        return -1;
    }
    if (namelen == 2U && name[0] == CTL_USER && name[1] == USER_CS_PATH) {
        return bsd_sysctl_bytes(k_cs_path, sizeof(k_cs_path), oldp, oldlenp);
    }
    if (namelen == 2U && name[0] == CTL_HW
        && (name[1] == HW_MACHINE_ARCH || name[1] == HW_MACHINE)) {
        return bsd_sysctl_bytes(k_arch, sizeof(k_arch), oldp, oldlenp);
    }
    if (namelen == 2U && name[0] == CTL_HW && name[1] == HW_PAGESIZE) {
        return bsd_sysctl_bytes(&pagesz, sizeof(pagesz), oldp, oldlenp);
    }
    if (namelen == 2U && name[0] == CTL_KERN && name[1] == KERN_OSTYPE) {
        return bsd_sysctl_bytes(k_os, sizeof(k_os), oldp, oldlenp);
    }
    if (namelen == 2U && name[0] == CTL_KERN && name[1] == KERN_OSRELEASE) {
        return bsd_sysctl_bytes(k_rel, sizeof(k_rel), oldp, oldlenp);
    }
    errno = ENOSYS;
    return -1;
}

static bool bsd_sysctl_args_valid(
    const void *oldp,
    const size_t *oldlenp,
    const void *newp,
    size_t newlen
)
{
    if ((oldp != NULL && oldlenp == NULL) || (newp == NULL && newlen != 0U)
        || (newp != NULL && newlen == 0U)) {
        errno = EINVAL;
        return false;
    }
    return true;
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
    if (name == NULL || namelen == 0U || namelen > 4U
        || !bsd_sysctl_args_valid(oldp, oldlenp, newp, newlen)) {
        errno = EINVAL;
        return -1;
    }
#ifndef MICROS_BSD_HOST_TEST
    {
        struct mib_req req;
        int r;

        memset(&req, 0, sizeof(req));
        req.op = newp != NULL ? MIB_OP_SET_OID : MIB_OP_GET_OID;
        req.oid_len = namelen;
        for (unsigned int i = 0U; i < namelen; ++i) {
            req.oid[i] = (int32_t)name[i];
        }
        r = bsd_mib_do_query(&req, oldp, oldlenp, newp, newlen);
        if (r <= 0) {
            return r;
        }
    }
#endif
    return bsd_sysctl_fallback_oid(name, namelen, oldp, oldlenp, newp, newlen);
}

int sysctlnametomib(const char *sname, int *name, size_t *namelenp)
{
    static const struct { const char *s; int a; int b; } k_map[] = {
        {"user.cs_path", CTL_USER, USER_CS_PATH},
        {"hw.machine_arch", CTL_HW, HW_MACHINE_ARCH},
        {"hw.machine", CTL_HW, HW_MACHINE},
        {"hw.pagesize", CTL_HW, HW_PAGESIZE},
        {"kern.ostype", CTL_KERN, KERN_OSTYPE},
        {"kern.osrelease", CTL_KERN, KERN_OSRELEASE},
    };
    size_t slen;

    if (sname == NULL || name == NULL || namelenp == NULL) {
        errno = EINVAL;
        return -1;
    }
    slen = strlen(sname);
    if (slen == 0U || slen >= 48U) {
        errno = ENOENT;
        return -1;
    }
#ifndef MICROS_BSD_HOST_TEST
    {
        struct mib_req req;
        struct mib_resp resp;
        int r;

        memset(&req, 0, sizeof(req));
        req.magic = MIB_PROTO_MAGIC;
        req.version = MIB_PROTO_VERSION;
        req.op = MIB_OP_NAME2OID;
        memcpy(req.name, sname, slen + 1U);
        r = bsd_mib_rpc(&req, &resp);
        if (r <= 0) {
            if (r < 0) {
                return -1;
            }
            if (*namelenp < (size_t)resp.oid_len) {
                *namelenp = (size_t)resp.oid_len;
                errno = ENOMEM;
                return -1;
            }
            for (uint32_t i = 0U; i < resp.oid_len; ++i) {
                name[i] = (int)resp.oid[i];
            }
            *namelenp = (size_t)resp.oid_len;
            return 0;
        }
    }
#endif
    for (size_t i = 0U; i < sizeof(k_map) / sizeof(k_map[0]); ++i) {
        if (strcmp(sname, k_map[i].s) == 0) {
            if (*namelenp < 2U) {
                *namelenp = 2U;
                errno = ENOMEM;
                return -1;
            }
            name[0] = k_map[i].a;
            name[1] = k_map[i].b;
            *namelenp = 2U;
            return 0;
        }
    }
    errno = ENOENT;
    return -1;
}

int sysctlbyname(
    const char *sname,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
)
{
    int oid[4];
    size_t oid_len = 4U;
    size_t slen;

    if (sname == NULL || !bsd_sysctl_args_valid(oldp, oldlenp, newp, newlen)) {
        errno = EINVAL;
        return -1;
    }
    slen = strlen(sname);
    if (slen == 0U || slen >= 48U) {
        errno = ENOENT;
        return -1;
    }
#ifndef MICROS_BSD_HOST_TEST
    {
        struct mib_req req;
        int r;

        memset(&req, 0, sizeof(req));
        req.op = newp != NULL ? MIB_OP_SET_NAME : MIB_OP_GET_NAME;
        memcpy(req.name, sname, slen + 1U);
        r = bsd_mib_do_query(&req, oldp, oldlenp, newp, newlen);
        if (r <= 0) {
            return r;
        }
    }
#endif
    if (sysctlnametomib(sname, oid, &oid_len) != 0) {
        return -1;
    }
    return bsd_sysctl_fallback_oid(oid, (unsigned int)oid_len, oldp, oldlenp, newp, newlen);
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
