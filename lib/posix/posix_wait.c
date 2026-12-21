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

int plibc_encode_wait_status(enum pm_exit_kind kind, int32_t code)
{
    switch (kind) {
    case PM_EXIT_NORMAL:
        return (code & 0xff) << 8;
    case PM_EXIT_SIGNALED:
        return code & 0xff;
    case PM_EXIT_FAULT:
        return wai_fault_cause_to_sig(code) | (code & 0x80);
    case PM_EXIT_STOPPED:
        return ((code & 0xff) << 8) | 0x7f;
    case PM_EXIT_CONTINUED:
        return 0xffff;
    case PM_EXIT_NONE:
    default:
        return 0;
    }
}

pid_t waitpid(pid_t pid, int *wstatus, int options)
{
    uint32_t pm_flags = 0;
    struct app_pm_result res = {0};
    enum app_client_error err;

    if ((options & ~(WNOHANG | WUNTRACED | WCONTINUED)) != 0) {
        return plibc_set_errno(EINVAL);
    }
    if ((options & WNOHANG) != 0) {
        pm_flags |= PM_WAIT_NOHANG;
    }
    if ((options & WUNTRACED) != 0) {
        pm_flags |= PM_WAIT_UNTRACED;
    }
    if ((options & WCONTINUED) != 0) {
        pm_flags |= PM_WAIT_CONTINUED;
    }
    for (;;) {
        sig_atomic_t before_ep = plibc_signal_epoch;

        res = (struct app_pm_result){0};
        if (pid > 0) {
            err = app_wait_flags((uint64_t)pid, pm_flags, &res);
        } else if (pid == -1) {
            err = app_wait_flags(0, pm_flags, &res);
        } else if (pid == 0) {
            err = app_wait_pgid(0, pm_flags, &res);
        } else {
            uint64_t pgid = (uint64_t)(-(pid + 1)) + 1U;

            err = app_wait_pgid(pgid, pm_flags, &res);
        }
        if (err == APP_CLIENT_OK && res.result == PM_RESULT_INTERRUPTED
            && plibc_should_restart_eintr(before_ep)) {
            continue;
        }
        break;
    }
    if (err != APP_CLIENT_OK || res.result != PM_RESULT_OK) {
        return plibc_fail_pm(err, res.result);
    }
    if (res.pid == 0) {
        return 0;
    }
    if (wstatus != NULL) {
        *wstatus = plibc_encode_wait_status(res.exit_kind, res.exit_code);
    }
    return (pid_t)res.pid;
}

pid_t wait(int *wstatus)
{
    return waitpid(-1, wstatus, 0);
}

int waitid(idtype_t idtype, id_t id, siginfo_t *infop, int options)
{
    uint32_t pm_flags = 0;
    uint64_t selector = 0;
    uint32_t child_uid = 0;
    bool traced_stop = false;
    struct app_pm_result res = {0};
    enum app_client_error err;

    if (idtype != P_ALL && idtype != P_PID && idtype != P_PGID) {
        return plibc_set_errno(EINVAL);
    }
    if (
        (options & ~(WEXITED | WSTOPPED | WCONTINUED | WNOHANG | WNOWAIT)) != 0
        || (options & (WEXITED | WSTOPPED | WCONTINUED)) == 0
    ) {
        return plibc_set_errno(EINVAL);
    }
    if (infop == NULL) {
        return plibc_set_errno(EFAULT);
    }
    if ((options & WNOHANG) != 0) {
        pm_flags |= PM_WAIT_NOHANG;
    }
    if ((options & WSTOPPED) != 0) {
        pm_flags |= PM_WAIT_UNTRACED;
    }
    if ((options & WCONTINUED) != 0) {
        pm_flags |= PM_WAIT_CONTINUED;
    }
    if ((options & WEXITED) == 0) {
        pm_flags |= PM_WAIT_NOEXITED;
    }
    if ((options & WNOWAIT) != 0) {
        pm_flags |= PM_WAIT_NOWAIT;
    }
    if (idtype == P_PID) {
        if (id == 0) {
            return plibc_set_errno(ECHILD);
        }
        selector = (uint64_t)id;
    } else if (idtype == P_PGID) {
        if (id == 0) {
            return plibc_set_errno(ECHILD);
        }
        pm_flags |= PM_WAIT_PGID;
        selector = (uint64_t)id;
    }
    for (;;) {
        sig_atomic_t before_ep = plibc_signal_epoch;

        res = (struct app_pm_result){0};
        err = app_waitid(selector, pm_flags, &child_uid, &traced_stop, &res);
        if (err == APP_CLIENT_OK && res.result == PM_RESULT_INTERRUPTED
            && plibc_should_restart_eintr(before_ep)) {
            continue;
        }
        break;
    }
    if (err != APP_CLIENT_OK || res.result != PM_RESULT_OK) {
        return plibc_fail_pm(err, res.result);
    }
    *infop = (siginfo_t){0};
    if (res.pid == 0) {
        return 0;
    }
    infop->si_signo = SIGCHLD;
    infop->si_pid = (pid_t)res.pid;
    infop->si_uid = child_uid;
    switch (res.exit_kind) {
    case PM_EXIT_NORMAL:
        infop->si_code = CLD_EXITED;
        infop->si_status = res.exit_code & 0xff;
        break;
    case PM_EXIT_SIGNALED:
        infop->si_code = (res.exit_code & 0x80) != 0 ? CLD_DUMPED : CLD_KILLED;
        infop->si_status = res.exit_code & 0x7f;
        break;
    case PM_EXIT_FAULT:
        infop->si_code = (res.exit_code & 0x80) != 0 ? CLD_DUMPED : CLD_KILLED;
        infop->si_status = wai_fault_cause_to_sig(res.exit_code);
        break;
    case PM_EXIT_STOPPED:
        infop->si_code = traced_stop ? CLD_TRAPPED : CLD_STOPPED;
        infop->si_status = res.exit_code & 0xff;
        break;
    case PM_EXIT_CONTINUED:
        infop->si_code = CLD_CONTINUED;
        infop->si_status = SIGCONT;
        break;
    case PM_EXIT_NONE:
    default:
        break;
    }
    return 0;
}
