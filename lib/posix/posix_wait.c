#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/wait.h>

static int wai_fault_cause_to_sig(int32_t cause)
{
    switch (cause & 0x7f) {
    case 0:
    case 1:
    case 4:
    case 5:
    case 6:
    case 7:
        return SIGBUS;
    case 2:
        return SIGILL;
    case 3:
        return SIGTRAP;
    case 12:
    case 13:
    case 15:
    default:
        return SIGSEGV;
    }
}

int micros_posix_encode_wait_status(enum micros_pm_exit_kind kind, int32_t code)
{
    switch (kind) {
    case MICROS_PM_EXIT_NORMAL:
        return (code & 0xff) << 8;
    case MICROS_PM_EXIT_SIGNALED:
        return code & 0xff;
    case MICROS_PM_EXIT_FAULT:
        return wai_fault_cause_to_sig(code) | (code & 0x80);
    case MICROS_PM_EXIT_STOPPED:
        return ((code & 0xff) << 8) | 0x7f;
    case MICROS_PM_EXIT_CONTINUED:
        return 0xffff;
    case MICROS_PM_EXIT_NONE:
    default:
        return 0;
    }
}

pid_t waitpid(pid_t pid, int *wstatus, int options)
{
    uint32_t pm_flags = 0;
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
        err = micros_application_wait_flags((uint64_t)pid, pm_flags, &res);
    } else if (pid == -1) {
        err = micros_application_wait_flags(0, pm_flags, &res);
    } else if (pid == 0) {
        err = micros_application_wait_pgid(0, pm_flags, &res);
    } else {
        uint64_t pgid = (uint64_t)(-(pid + 1)) + 1U;

        err = micros_application_wait_pgid(pgid, pm_flags, &res);
    }
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    if (res.pid == 0) {
        return 0;
    }
    if (wstatus != NULL) {
        *wstatus = micros_posix_encode_wait_status(res.exit_kind, res.exit_code);
    }
    return (pid_t)res.pid;
}

pid_t wait(int *wstatus)
{
    return waitpid(-1, wstatus, 0);
}
