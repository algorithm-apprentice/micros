#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cgroup.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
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

static void psc_fetch_hostname(char dst[MICROS_UTS_HOSTNAME_MAX])
{
    struct micros_application_container_info info = {0};
    struct micros_application_pm_result pm_res = {0};
    int saved = errno;

    memset(dst, 0, MICROS_UTS_HOSTNAME_MAX);
    if (micros_application_container_get_info(&info, dst, MICROS_UTS_HOSTNAME_MAX, &pm_res)
            != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
        || dst[0] == '\0') {
        memcpy(dst, "micros", 7U);
    }
    errno = saved;
}

int uname(struct utsname *name)
{
    char host[MICROS_UTS_HOSTNAME_MAX];

    if (name == NULL) {
        errno = EINVAL;
        return -1;
    }
    psc_fetch_hostname(host);
    psc_copy_field(name->sysname, "micros");
    psc_copy_field(name->nodename, host);
    psc_copy_field(name->release, "0.1.0");
    psc_copy_field(name->version, "micros 0.1.0");
    psc_copy_field(name->machine, "riscv64");
    return 0;
}

int gethostname(char *name, size_t namelen)
{
    char host[MICROS_UTS_HOSTNAME_MAX];
    size_t len;

    if (name == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (namelen == 0) {
        errno = ENAMETOOLONG;
        return -1;
    }
    psc_fetch_hostname(host);
    len = strlen(host);
    if (len + 1U > namelen) {
        memcpy(name, host, namelen - 1U);
        name[namelen - 1U] = '\0';
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, host, len + 1U);
    return 0;
}

static int psc_map_container_pm_error(
    enum micros_application_client_error err,
    enum micros_pm_result res,
    bool busy_as_eexist
)
{
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(EINVAL);
    }
    switch (res) {
    case MICROS_PM_RESULT_OK:
        return 0;
    case MICROS_PM_RESULT_ACCESS:
    case MICROS_PM_RESULT_SANDBOX:
        return micros_posix_set_errno(EPERM);
    case MICROS_PM_RESULT_NOT_FOUND:
        return micros_posix_set_errno(ENOENT);
    case MICROS_PM_RESULT_BUSY:
        return micros_posix_set_errno(busy_as_eexist ? EEXIST : EBUSY);
    case MICROS_PM_RESULT_NO_SPACE:
        return micros_posix_set_errno(ENOSPC);
    default:
        return micros_posix_set_errno(EINVAL);
    }
}

int sethostname(const char *name, size_t len)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (name == NULL || len == 0U || len >= MICROS_UTS_HOSTNAME_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_sethostname(name, len, &res);
    return psc_map_container_pm_error(err, res.result, false);
}

int unshare(int flags)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (flags <= 0 || ((uint32_t)flags & ~MICROS_CLONE_DEFINED_MASK) != 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_unshare((uint32_t)flags, &res);
    return psc_map_container_pm_error(err, res.result, false);
}

int setns(int ns_id, int nstype)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;
    int ns_cap = 0;

    if (nstype == CLONE_NEWNS) {
        ns_cap = (int)MICROS_MNT_NS_CAPACITY;
    } else if (nstype == CLONE_NEWUTS) {
        ns_cap = (int)MICROS_UTS_NS_CAPACITY;
    } else if (nstype == CLONE_NEWPID) {
        ns_cap = (int)MICROS_PID_NS_CAPACITY;
    } else if (nstype == CLONE_NEWNET) {
        ns_cap = (int)MICROS_NET_NS_CAPACITY;
    } else {
        return micros_posix_set_errno(EINVAL);
    }
    if (ns_id < 0 || ns_id >= ns_cap) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_setns((uint32_t)nstype, (uint32_t)ns_id, &res);
    return psc_map_container_pm_error(err, res.result, false);
}

int sched_getcpu(void)
{
    micros_runtime_result_t r = micros_runtime_thread_getcpu();

    if (r < 0) {
        return micros_posix_set_errno(ENOSYS);
    }
    return (int)r;
}

int sched_setaffinity(pid_t pid, size_t cpusetsize, const cpu_set_t *mask)
{
    uint64_t bits;

    if (mask == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (pid < 0 || cpusetsize < sizeof(cpu_set_t)) {
        return micros_posix_set_errno(EINVAL);
    }
    bits = (uint64_t)mask->__bits[0];
    if (bits == 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    if (pid == 0) {
        micros_runtime_result_t r = micros_runtime_thread_set_affinity(bits);

        if (r <= 0) {
            return micros_posix_set_errno(
                r == MICROS_SYSCALL_ABI_UNAUTHORIZED ? EPERM : EINVAL
            );
        }
        return 0;
    }
    {
        struct micros_application_pm_result res = {0};
        uint64_t eff = 0U;
        enum micros_application_client_error err =
            micros_application_set_affinity((uint64_t)pid, bits, &eff, &res);

        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
            if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_NOT_FOUND) {
                return micros_posix_set_errno(ESRCH);
            }
            return psc_map_container_pm_error(err, res.result, false);
        }
        return 0;
    }
}

int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t *mask)
{
    if (mask == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (pid < 0 || cpusetsize < sizeof(cpu_set_t)) {
        return micros_posix_set_errno(EINVAL);
    }
    memset(mask, 0, cpusetsize);
    if (pid == 0) {
        micros_runtime_result_t r = micros_runtime_thread_get_affinity();

        if (r <= 0) {
            return micros_posix_set_errno(
                r == MICROS_SYSCALL_ABI_UNAUTHORIZED ? EPERM : EINVAL
            );
        }
        mask->__bits[0] = (unsigned long)r;
        return 0;
    }
    {
        struct micros_application_pm_result res = {0};
        uint64_t eff = 0U;
        enum micros_application_client_error err =
            micros_application_get_affinity((uint64_t)pid, &eff, &res);

        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
            if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_NOT_FOUND) {
                return micros_posix_set_errno(ESRCH);
            }
            return psc_map_container_pm_error(err, res.result, false);
        }
        mask->__bits[0] = (unsigned long)eff;
        return 0;
    }
}

int cgroup_create(const char *name)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (name == NULL || name[0] == '\0') {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_cgroup_create(name, &res);
    return psc_map_container_pm_error(err, res.result, true);
}

int cgroup_delete(const char *name)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (name == NULL || name[0] == '\0') {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_cgroup_delete(name, &res);
    return psc_map_container_pm_error(err, res.result, false);
}

int cgroup_set_limit(const char *name, int limit_kind, uint64_t value)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (name == NULL || name[0] == '\0' || limit_kind <= 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_cgroup_set_limit(name, (uint32_t)limit_kind, value, &res);
    return psc_map_container_pm_error(err, res.result, false);
}

int cgroup_attach(const char *name, pid_t pid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (name == NULL || name[0] == '\0' || pid < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_container_cgroup_attach(name, (uint64_t)pid, &res);
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_NO_SPACE) {
        return micros_posix_set_errno(EAGAIN);
    }
    return psc_map_container_pm_error(err, res.result, false);
}

int cgroup_stat(struct cgroup_stat *entries, size_t max_entries)
{
    struct micros_cgroup_snapshot *snap;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (entries == NULL && max_entries > 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    snap = malloc(sizeof(*snap));
    if (snap == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    err = micros_application_container_cgroup_query(snap, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        free(snap);
        return psc_map_container_pm_error(err, res.result, false);
    }
    size_t n = snap->count;
    if (n > MICROS_CGROUP_CAPACITY) {
        n = MICROS_CGROUP_CAPACITY;
    }
    _Static_assert(
        sizeof(struct cgroup_stat) == sizeof(struct micros_cgroup_stat_entry),
        "struct cgroup_stat must match struct micros_cgroup_stat_entry"
    );
    size_t copy_n = n < max_entries ? n : max_entries;
    for (size_t i = 0U; i < copy_n; ++i) {
        memcpy(&entries[i], &snap->entries[i], sizeof(entries[i]));
    }
    free(snap);
    return (int)n;
}

static long psc_runtime_net_option(uint64_t feature_bit)
{
    struct micros_load_info li;
    struct micros_application_pm_result pm_res = {0};
    int saved = errno;
    long result = -1;

    if (
        micros_application_sysconf_info(&li, &pm_res) == MICROS_APPLICATION_CLIENT_OK
        && pm_res.result == MICROS_PM_RESULT_OK
        && (li.runtime_features & feature_bit) != 0U
    ) {
        result = _POSIX_VERSION;
    }
    errno = saved;
    return result;
}

long sysconf(int name)
{
    switch (name) {
    case _SC_ARG_MAX:
        return ARG_MAX;
    case _SC_CHILD_MAX:
        return 48;
    case _SC_CLK_TCK:
        return 100;
    case _SC_NGROUPS_MAX:
        return NGROUPS_MAX;
    case _SC_OPEN_MAX: {
        uint64_t cur = 0;
        uint64_t max = 0;
        struct micros_application_pm_result pm_res = {0};

        if (
            micros_application_getrlimit(MICROS_PM_RLIMIT_NOFILE, &cur, &max, &pm_res)
                == MICROS_APPLICATION_CLIENT_OK
            && pm_res.result == MICROS_PM_RESULT_OK
        ) {
            return (long)cur;
        }
        return OPEN_MAX;
    }
    case _SC_PAGESIZE:
        return 4096;
    case _SC_VERSION:
        return _POSIX_VERSION;
    case _SC_2_VERSION:
        return _POSIX2_VERSION;
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN: {
        struct micros_load_info li;
        struct micros_application_pm_result pm_res;

        if (
            micros_application_sysconf_info(&li, &pm_res) == MICROS_APPLICATION_CLIENT_OK
            && pm_res.result == MICROS_PM_RESULT_OK
            && li.online_harts > 0U
        ) {
            return (long)li.online_harts;
        }
        return 1;
    }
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
    case _SC_JOB_CONTROL:
        return _POSIX_JOB_CONTROL;
    case _SC_SAVED_IDS:
        return _POSIX_SAVED_IDS;
    case _SC_THREADS:
        return _POSIX_THREADS;
    case _SC_THREAD_ATTR_STACKADDR:
        return _POSIX_THREAD_ATTR_STACKADDR;
    case _SC_THREAD_ATTR_STACKSIZE:
        return _POSIX_THREAD_ATTR_STACKSIZE;
    case _SC_THREAD_PROCESS_SHARED:
        return _POSIX_THREAD_PROCESS_SHARED;
    case _SC_TIMERS:
        return _POSIX_TIMERS;
    case _SC_MONOTONIC_CLOCK:
        return _POSIX_MONOTONIC_CLOCK;
    case _SC_CLOCK_SELECTION:
        return _POSIX_CLOCK_SELECTION;
    case _SC_TIMEOUTS:
        return _POSIX_TIMEOUTS;
    case _SC_MAPPED_FILES:
        return _POSIX_MAPPED_FILES;
    case _SC_MEMORY_PROTECTION:
        return _POSIX_MEMORY_PROTECTION;
    case _SC_SHARED_MEMORY_OBJECTS:
        return _POSIX_SHARED_MEMORY_OBJECTS;
    case _SC_SEMAPHORES:
        return _POSIX_SEMAPHORES;
    case _SC_MESSAGE_PASSING:
        return _POSIX_MESSAGE_PASSING;
    case _SC_FSYNC:
        return _POSIX_FSYNC;
    case _SC_BARRIERS:
        return _POSIX_BARRIERS;
    case _SC_SPIN_LOCKS:
        return _POSIX_SPIN_LOCKS;
    case _SC_READER_WRITER_LOCKS:
        return _POSIX_READER_WRITER_LOCKS;
    case _SC_REGEXP:
        return _POSIX_REGEXP;
    case _SC_SHELL:
        return _POSIX_SHELL;
    case _SC_REALTIME_SIGNALS:
        return _POSIX_REALTIME_SIGNALS;
    case _SC_ASYNCHRONOUS_IO:
        return _POSIX_ASYNCHRONOUS_IO;
    case _SC_RTSIG_MAX:
        return RTSIG_MAX;
    case _SC_SIGQUEUE_MAX:
        return SIGQUEUE_MAX;
    case _SC_AIO_LISTIO_MAX:
        return AIO_LISTIO_MAX;
    case _SC_AIO_MAX:
        return AIO_MAX;
    case _SC_AIO_PRIO_DELTA_MAX:
        return AIO_PRIO_DELTA_MAX;
    case _SC_SEM_NSEMS_MAX:
        return SEM_NSEMS_MAX;
    case _SC_SEM_VALUE_MAX:
        return SEM_VALUE_MAX;
    case _SC_MQ_OPEN_MAX:
        return MQ_OPEN_MAX;
    case _SC_MQ_PRIO_MAX:
        return MQ_PRIO_MAX;
    case _SC_THREAD_KEYS_MAX:
        return PTHREAD_KEYS_MAX;
    case _SC_THREAD_THREADS_MAX:
        return PTHREAD_THREADS_MAX;
    case _SC_THREAD_DESTRUCTOR_ITERATIONS:
        return PTHREAD_DESTRUCTOR_ITERATIONS;
    case _SC_THREAD_STACK_MIN:
        return PTHREAD_STACK_MIN;
    case _SC_STREAM_MAX:
        return FOPEN_MAX;
    case _SC_ATEXIT_MAX:
        return ATEXIT_MAX;
    case _SC_TIMER_MAX:
        return TIMER_MAX;
    case _SC_DELAYTIMER_MAX:
        return DELAYTIMER_MAX;
    case _SC_TTY_NAME_MAX:
        return TTY_NAME_MAX;
    case _SC_TZNAME_MAX:
        return TZNAME_MAX;
    case _SC_THREAD_SAFE_FUNCTIONS:
        return _POSIX_THREAD_SAFE_FUNCTIONS;
    case _SC_CPUTIME:
        return _POSIX_CPUTIME;
    case _SC_THREAD_CPUTIME:
        return _POSIX_THREAD_CPUTIME;
    case _SC_SYNCHRONIZED_IO:
        return _POSIX_SYNCHRONIZED_IO;
    case _SC_SPAWN:
        return _POSIX_SPAWN;
    case _SC_MEMLOCK:
        return _POSIX_MEMLOCK;
    case _SC_MEMLOCK_RANGE:
        return _POSIX_MEMLOCK_RANGE;
    case _SC_V8_LP64_OFF64:
        return _POSIX_V8_LP64_OFF64;
    case _SC_V8_LPBIG_OFFBIG:
        return _POSIX_V8_LPBIG_OFFBIG;
    case _SC_XOPEN_VERSION:
        return _XOPEN_VERSION;
    case _SC_XOPEN_UNIX:
        return _XOPEN_UNIX;
    case _SC_XOPEN_CRYPT:
        return _XOPEN_CRYPT;
    case _SC_XOPEN_SHM:
        return _XOPEN_SHM;
    case _SC_RAW_SOCKETS:
        return psc_runtime_net_option(MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS);
    case _SC_IPV6:
        return psc_runtime_net_option(MICROS_RUNTIME_FEATURE_NET_IPV6);
    case _SC_PRIORITIZED_IO:
    case _SC_TYPED_MEMORY_OBJECTS:
    case _SC_V8_ILP32_OFF32:
    case _SC_V8_ILP32_OFFBIG:
        return -1;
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
