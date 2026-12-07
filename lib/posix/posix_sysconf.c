#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static void psc_copy_field(char dst[65], const char *src)
{
    size_t len = strlen(src);

    if (len >= 65U) {
        len = 64U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int uname(struct utsname *name)
{
    if (name == NULL) {
        errno = EINVAL;
        return -1;
    }
    psc_copy_field(name->sysname, "micros");
    psc_copy_field(name->nodename, "micros");
    psc_copy_field(name->release, "0.1.0");
    psc_copy_field(name->version, "micros 0.1.0");
    psc_copy_field(name->machine, "riscv64");
    return 0;
}

int gethostname(char *name, size_t namelen)
{
    static const char host[] = "micros";
    size_t len = sizeof(host) - 1U;

    if (name == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (namelen == 0) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (len + 1U > namelen) {
        memcpy(name, host, namelen - 1U);
        name[namelen - 1U] = '\0';
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, host, len + 1U);
    return 0;
}

long sysconf(int name)
{
    switch (name) {
    case _SC_ARG_MAX:
        return ARG_MAX;
    case _SC_CHILD_MAX:
        return 16;
    case _SC_CLK_TCK:
        return 100;
    case _SC_NGROUPS_MAX:
        return NGROUPS_MAX;
    case _SC_OPEN_MAX:
        return OPEN_MAX;
    case _SC_PAGESIZE:
        return 4096;
    case _SC_VERSION:
        return 202405L;
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN:
        return 1;
    case _SC_LINE_MAX:
        return LINE_MAX;
    case _SC_LOGIN_NAME_MAX:
        return LOGIN_NAME_MAX;
    case _SC_GETPW_R_SIZE_MAX:
    case _SC_GETGR_R_SIZE_MAX:
        return 512;
    case _SC_HOST_NAME_MAX:
        return HOST_NAME_MAX;
    case _SC_RE_DUP_MAX:
        return RE_DUP_MAX;
    default:
        errno = EINVAL;
        return -1;
    }
}

static long psc_pathconf_value(int name)
{
    switch (name) {
    case _PC_LINK_MAX:
        return 127;
    case _PC_MAX_CANON:
        return 255;
    case _PC_MAX_INPUT:
        return 255;
    case _PC_NAME_MAX:
        return NAME_MAX;
    case _PC_PATH_MAX:
        return PATH_MAX;
    case _PC_PIPE_BUF:
        return PIPE_BUF;
    case _PC_CHOWN_RESTRICTED:
        return 1;
    case _PC_NO_TRUNC:
        return 1;
    default:
        errno = EINVAL;
        return -1;
    }
}

long pathconf(const char *path, int name)
{
    struct stat st;

    if (path == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (stat(path, &st) != 0) {
        return -1;
    }
    return psc_pathconf_value(name);
}

long fpathconf(int fd, int name)
{
    struct stat st;

    if (fstat(fd, &st) != 0) {
        return -1;
    }
    return psc_pathconf_value(name);
}
