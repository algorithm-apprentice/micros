#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

void micros_posix_fill_rusage(
    const struct micros_pm_rusage_snapshot *snap,
    struct rusage *out
)
{
    memset(out, 0, sizeof(*out));
    out->ru_utime.tv_sec = (time_t)(snap->utime_ns / MICROS_CLOCK_NS_PER_SEC);
    out->ru_utime.tv_usec = (suseconds_t)((snap->utime_ns % MICROS_CLOCK_NS_PER_SEC) / 1000U);
    out->ru_stime.tv_sec = (time_t)(snap->stime_ns / MICROS_CLOCK_NS_PER_SEC);
    out->ru_stime.tv_usec = (suseconds_t)((snap->stime_ns % MICROS_CLOCK_NS_PER_SEC) / 1000U);
    out->ru_maxrss = (long)snap->maxrss_kib;
    out->ru_minflt = (long)snap->minflt;
    out->ru_majflt = (long)snap->majflt;
    out->ru_nvcsw = (long)snap->nvcsw;
    out->ru_nivcsw = (long)snap->nivcsw;
}

int getrusage(int who, struct rusage *r_usage)
{
    struct micros_pm_rusage_snapshot snap = {0};
    struct micros_application_pm_result res = {0};
    uint32_t pm_who;
    enum micros_application_client_error err;

    if (r_usage == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (who == RUSAGE_SELF) {
        pm_who = MICROS_PM_RUSAGE_SELF;
    } else if (who == RUSAGE_CHILDREN) {
        pm_who = MICROS_PM_RUSAGE_CHILDREN;
    } else {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getrusage(pm_who, &snap, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    micros_posix_fill_rusage(&snap, r_usage);
    return 0;
}

int getrlimit(int resource, struct rlimit *rlp)
{
    uint64_t cur = 0;
    uint64_t max = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (rlp == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (resource < RLIMIT_CORE || resource > RLIMIT_CPU) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getrlimit((uint32_t)resource, &cur, &max, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    rlp->rlim_cur = cur;
    rlp->rlim_max = max;
    return 0;
}

int setrlimit(int resource, const struct rlimit *rlp)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (rlp == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (resource < RLIMIT_CORE || resource > RLIMIT_CPU || rlp->rlim_cur > rlp->rlim_max) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_setrlimit((uint32_t)resource, rlp->rlim_cur, rlp->rlim_max, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

clock_t times(struct tms *buffer)
{
    uint64_t utime_ns = 0;
    uint64_t stime_ns = 0;
    uint64_t cutime_ns = 0;
    uint64_t cstime_ns = 0;
    struct micros_application_pm_result res = {0};
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;
    uint64_t mono_ns;

    err = micros_application_times(&utime_ns, &stime_ns, &cutime_ns, &cstime_ns, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        (void)micros_posix_fail_pm(err, res.result);
        return (clock_t)-1;
    }
    err = micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        (void)micros_posix_fail_pm(err, tr.result);
        return (clock_t)-1;
    }
    /* _SC_CLK_TCK == 100 -> 10,000,000 ns per tick */
    if (buffer != NULL) {
        buffer->tms_utime = (clock_t)(utime_ns / UINT64_C(10000000));
        buffer->tms_stime = (clock_t)(stime_ns / UINT64_C(10000000));
        buffer->tms_cutime = (clock_t)(cutime_ns / UINT64_C(10000000));
        buffer->tms_cstime = (clock_t)(cstime_ns / UINT64_C(10000000));
    }
    mono_ns = tr.sec * MICROS_CLOCK_NS_PER_SEC + tr.nsec;
    return (clock_t)(mono_ns / UINT64_C(10000000));
}

pid_t wait4(pid_t pid, int *wstatus, int options, struct rusage *rusage)
{
    uint32_t pm_flags = 0;
    uint64_t selector = 0;
    struct micros_pm_rusage_snapshot snap = {0};
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if ((options & ~(WNOHANG | WUNTRACED | WCONTINUED)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if ((options & WNOHANG) != 0) {
        pm_flags |= MICROS_PM_WAIT_NOHANG;
    }
    if ((options & WUNTRACED) != 0) {
        pm_flags |= MICROS_PM_WAIT_UNTRACED;
    }
    if ((options & WCONTINUED) != 0) {
        pm_flags |= MICROS_PM_WAIT_CONTINUED;
    }
    if (pid > 0) {
        selector = (uint64_t)pid;
    } else if (pid == -1) {
        selector = 0;
    } else if (pid == 0) {
        pm_flags |= MICROS_PM_WAIT_PGID;
        selector = 0;
    } else {
        pm_flags |= MICROS_PM_WAIT_PGID;
        selector = (uint64_t)(-(pid + 1)) + 1U;
    }
    err = micros_application_wait_rusage(
        selector, pm_flags, rusage != NULL ? &snap : NULL, &res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    if (res.pid == 0) {
        return 0;
    }
    if (wstatus != NULL) {
        *wstatus = micros_posix_encode_wait_status(res.exit_kind, res.exit_code);
    }
    if (rusage != NULL) {
        micros_posix_fill_rusage(&snap, rusage);
    }
    return (pid_t)res.pid;
}

pid_t wait3(int *wstatus, int options, struct rusage *rusage)
{
    return wait4(-1, wstatus, options, rusage);
}

static bool prio_which_to_pm(int which, uint32_t *pm_which)
{
    if (which == PRIO_PROCESS) {
        *pm_which = MICROS_PM_PRIO_PROCESS;
        return true;
    }
    if (which == PRIO_PGRP) {
        *pm_which = MICROS_PM_PRIO_PGRP;
        return true;
    }
    if (which == PRIO_USER) {
        *pm_which = MICROS_PM_PRIO_USER;
        return true;
    }
    return false;
}

int getpriority(int which, id_t who)
{
    uint32_t pm_which = 0;
    int32_t nice_val = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (!prio_which_to_pm(which, &pm_which)) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getpriority(pm_which, (uint64_t)who, &nice_val, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return (int)nice_val;
}

int setpriority(int which, id_t who, int value)
{
    uint32_t pm_which = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (!prio_which_to_pm(which, &pm_which)) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_setpriority(pm_which, (uint64_t)who, (int32_t)value, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int nice(int incr)
{
    int32_t cur = 0;
    int64_t target;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (incr < 0 && geteuid() != 0) {
        return micros_posix_set_errno(EPERM);
    }
    err = micros_application_getpriority(MICROS_PM_PRIO_PROCESS, 0, &cur, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    target = (int64_t)cur + (int64_t)incr;
    if (target < MICROS_PM_NICE_MIN) {
        target = MICROS_PM_NICE_MIN;
    } else if (target > MICROS_PM_NICE_MAX) {
        target = MICROS_PM_NICE_MAX;
    }
    err = micros_application_setpriority(MICROS_PM_PRIO_PROCESS, 0, (int32_t)target, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_DENIED) {
            return micros_posix_set_errno(EPERM);
        }
        return micros_posix_fail_pm(err, res.result);
    }
    return (int)target;
}
