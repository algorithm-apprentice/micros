#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

/* Per-thread (or process-wide when single-threaded) signal epoch lives in posix_crt.c. */

struct sig_handler_slot {
    union {
        void (*handler)(int);
        void (*sigaction_fn)(int, siginfo_t *, void *);
    } fn;
    sigset_t mask;
    int flags;
};

static struct sig_handler_slot sig_table[NSIG];

bool micros_posix_signal_dispatch_user(int signum, const siginfo_t *fwd_info)
{
    if (signum < 1 || signum >= NSIG) {
        return false;
    }
    struct sig_handler_slot slot = sig_table[signum];

    if (slot.fn.handler == SIG_IGN && (slot.flags & SA_SIGINFO) == 0) {
        return true;
    }
    bool is_siginfo = (slot.flags & SA_SIGINFO) != 0 && slot.fn.sigaction_fn != NULL;
    bool is_handler = !is_siginfo && slot.fn.handler != NULL
        && slot.fn.handler != SIG_DFL && slot.fn.handler != SIG_IGN;

    if (!is_siginfo && !is_handler) {
        return false;
    }
    int saved_errno = errno;
    sigset_t old_mask = 0;
    sigset_t block_mask = slot.mask;

    if ((slot.flags & SA_NODEFER) == 0) {
        block_mask |= SIGNAL_BIT((uint32_t)signum);
    }
    if ((slot.flags & SA_RESETHAND) != 0) {
        struct micros_application_sigaction_result ignored = {0};

        sig_table[signum] = (struct sig_handler_slot){0};
        (void)micros_application_sigaction((uint32_t)signum, MICROS_SIG_DFL, NULL, 0, 0, &ignored);
    }
    if (micros_posix_pthread_hooks != NULL) {
        (void)micros_posix_pthread_hooks->sigmask_hook(SIG_BLOCK, &block_mask, &old_mask, false);
    }
    {
        volatile sig_atomic_t *ep = micros_posix_signal_epoch_location();
        sig_atomic_t cur = *ep;

        *ep = cur == INT_MAX ? 0 : cur + 1;
    }
    if (is_siginfo) {
        siginfo_t info = {0};

        if (fwd_info != NULL) {
            info = *fwd_info;
        }
        info.si_signo = signum;
        slot.fn.sigaction_fn(signum, &info, NULL);
    } else {
        slot.fn.handler(signum);
    }
    if (micros_posix_pthread_hooks != NULL) {
        (void)micros_posix_pthread_hooks->sigmask_hook(SIG_SETMASK, &old_mask, NULL, false);
    }
    errno = saved_errno;
    return true;
}

static void sig_dispatch_trampoline(uint32_t signo, struct signal_frame *frame)
{
    int saved_errno = errno;

    if (signo >= 1U && signo < NSIG) {
        if (
            micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->sig_accept_or_forward != NULL
            && !micros_posix_pthread_hooks->sig_accept_or_forward((int)signo, frame)
        ) {
            errno = saved_errno;
            return;
        }
        struct sig_handler_slot slot = sig_table[signo];

        {
        volatile sig_atomic_t *ep = micros_posix_signal_epoch_location();
        sig_atomic_t cur = *ep;

        *ep = cur == INT_MAX ? 0 : cur + 1;
    }
        if ((slot.flags & SA_RESETHAND) != 0) {
            sig_table[signo] = (struct sig_handler_slot){0};
        }
        if ((slot.flags & SA_SIGINFO) != 0 && slot.fn.sigaction_fn != NULL) {
            siginfo_t info = {0};

            info.si_signo = (int)signo;
            if (frame != NULL) {
                info.si_code = frame->si_code;
                info.si_pid = (pid_t)frame->si_pid;
                info.si_uid = (uid_t)frame->si_uid;
                info.si_value.sival_ptr = (void *)(uintptr_t)frame->si_value;
            }
            slot.fn.sigaction_fn((int)signo, &info, frame);
        } else if (slot.fn.handler != NULL && slot.fn.handler != SIG_DFL && slot.fn.handler != SIG_IGN) {
            slot.fn.handler((int)signo);
        }
    }
    errno = saved_errno;
}

int sigemptyset(sigset_t *set)
{
    if (set == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    *set = 0;
    return 0;
}

int sigfillset(sigset_t *set)
{
    if (set == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    *set = SIGNAL_ALL_MASK;
    return 0;
}

int sigaddset(sigset_t *set, int signum)
{
    if (set == NULL || signum < 1 || signum >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    *set |= SIGNAL_BIT((uint32_t)signum);
    return 0;
}

int sigdelset(sigset_t *set, int signum)
{
    if (set == NULL || signum < 1 || signum >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    *set &= ~SIGNAL_BIT((uint32_t)signum);
    return 0;
}

int sigismember(const sigset_t *set, int signum)
{
    if (set == NULL || signum < 1 || signum >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    return (*set & SIGNAL_BIT((uint32_t)signum)) != 0 ? 1 : 0;
}

int sigaction(
    int signum,
    const struct sigaction *restrict act,
    struct sigaction *restrict oldact
)
{
    struct micros_application_sigaction_result res = {0};
    enum micros_application_client_error err;
    struct sig_handler_slot prev;

    if (signum < 1 || signum >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    prev = sig_table[signum];
    if (act == NULL) {
        err = micros_application_sigaction(
            (uint32_t)signum, MICROS_SIG_DFL, NULL, 0, PM_SIGACTION_QUERY_ONLY, &res
        );
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
            return micros_posix_fail_pm(err, res.result);
        }
    } else {
        uint32_t disp = MICROS_SIG_DFL;
        signal_handler_t fn = NULL;
        uint32_t pm_flags = 0;
        uint64_t pm_mask = 0;
        struct sig_handler_slot next = {0};
        struct micros_application_sigprocmask_result mask_res = {0};
        bool masked = false;

        if (
            (act->sa_flags & ~(SA_NOCLDSTOP | SA_RESETHAND | SA_NODEFER | SA_SIGINFO)) != 0
        ) {
            return micros_posix_set_errno(EINVAL);
        }
        if ((act->sa_flags & SA_NOCLDSTOP) != 0) {
            pm_flags |= MICROS_SA_NOCLDSTOP;
        }
        if ((act->sa_flags & SA_RESETHAND) != 0) {
            pm_flags |= MICROS_SA_RESETHAND;
        }
        if ((act->sa_flags & SA_NODEFER) != 0) {
            pm_flags |= MICROS_SA_NODEFER;
        }
        if ((act->sa_flags & SA_SIGINFO) != 0) {
            if (act->sa_sigaction == NULL) {
                return micros_posix_set_errno(EINVAL);
            }
            disp = MICROS_SIG_CATCH;
            fn = sig_dispatch_trampoline;
            pm_mask = act->sa_mask & SIGNAL_ALL_MASK;
            next.fn.sigaction_fn = act->sa_sigaction;
            next.mask = pm_mask;
            next.flags = act->sa_flags;
        } else if (act->sa_handler == SIG_ERR) {
            return micros_posix_set_errno(EINVAL);
        } else if (act->sa_handler == SIG_DFL) {
            disp = MICROS_SIG_DFL;
        } else if (act->sa_handler == SIG_IGN) {
            disp = MICROS_SIG_IGN;
            next.fn.handler = SIG_IGN;
        } else {
            disp = MICROS_SIG_CATCH;
            fn = sig_dispatch_trampoline;
            pm_mask = act->sa_mask & SIGNAL_ALL_MASK;
            next.fn.handler = act->sa_handler;
            next.mask = pm_mask;
            next.flags = act->sa_flags;
        }
        if (signum != SIGKILL && signum != SIGSTOP) {
            if (
                micros_application_sigprocmask(
                    MICROS_SIG_BLOCK, SIGNAL_BIT((uint32_t)signum), &mask_res
                ) == MICROS_APPLICATION_CLIENT_OK
                && mask_res.result == PM_RESULT_OK
            ) {
                masked = true;
            }
        }
        prev = sig_table[signum];
        if (disp == MICROS_SIG_CATCH) {
            sig_table[signum] = next;
        }
        err = micros_application_sigaction((uint32_t)signum, disp, fn, pm_mask, pm_flags, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
            if (disp == MICROS_SIG_CATCH) {
                sig_table[signum] = prev;
            }
            if (masked) {
                struct micros_application_sigprocmask_result ignored = {0};

                (void)micros_application_sigprocmask(
                    MICROS_SIG_SETMASK, mask_res.old_mask, &ignored
                );
            }
            return micros_posix_fail_pm(err, res.result);
        }
        if (disp != MICROS_SIG_CATCH) {
            sig_table[signum] = next;
        }
        if (masked) {
            struct micros_application_sigprocmask_result ignored = {0};

            (void)micros_application_sigprocmask(
                MICROS_SIG_SETMASK, mask_res.old_mask, &ignored
            );
        }
    }
    if (oldact != NULL) {
        oldact->sa_handler = SIG_DFL;
        oldact->sa_sigaction = NULL;
        oldact->sa_mask = res.mask;
        oldact->sa_flags = 0;
        if ((res.flags & MICROS_SA_NOCLDSTOP) != 0) {
            oldact->sa_flags |= SA_NOCLDSTOP;
        }
        if ((res.flags & MICROS_SA_RESETHAND) != 0) {
            oldact->sa_flags |= SA_RESETHAND;
        }
        if ((res.flags & MICROS_SA_NODEFER) != 0) {
            oldact->sa_flags |= SA_NODEFER;
        }
        if (res.disposition == MICROS_SIG_IGN) {
            oldact->sa_handler = SIG_IGN;
        } else if (res.disposition == MICROS_SIG_CATCH) {
            if ((prev.flags & SA_SIGINFO) != 0) {
                oldact->sa_sigaction = prev.fn.sigaction_fn;
                oldact->sa_flags |= SA_SIGINFO;
            } else {
                oldact->sa_handler = prev.fn.handler != NULL ? prev.fn.handler : SIG_DFL;
            }
        }
    }
    return 0;
}

void (*signal(int signum, void (*handler)(int)))(int)
{
    struct sigaction act;
    struct sigaction oldact;

    act.sa_handler = handler;
    act.sa_sigaction = NULL;
    act.sa_mask = 0;
    act.sa_flags = 0;
    if (sigaction(signum, &act, &oldact) != 0) {
        return SIG_ERR;
    }
    return oldact.sa_handler;
}

int siginterrupt(int sig, int flag)
{
    struct sigaction act;

    if (sigaction(sig, NULL, &act) != 0) {
        return -1;
    }
    if (flag == 0) {
        /* SA_RESTART is intentionally unsupported per ADR-0164. */
        return micros_posix_set_errno(ENOTSUP);
    }
    act.sa_flags &= ~SA_RESTART;
    return sigaction(sig, &act, NULL);
}

int sigprocmask(int how, const sigset_t *restrict set, sigset_t *restrict oldset)
{
    if (micros_posix_pthread_hooks != NULL) {
        int rc = micros_posix_pthread_hooks->sigmask_hook(how, set, oldset, true);

        return rc == 0 ? 0 : micros_posix_set_errno(rc);
    }
    struct micros_application_sigprocmask_result res = {0};
    enum micros_application_client_error err;
    uint32_t pm_how = MICROS_SIG_QUERY;
    uint64_t pm_mask = 0;

    if (set != NULL) {
        if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) {
            return micros_posix_set_errno(EINVAL);
        }
        pm_how = (uint32_t)how;
        pm_mask = *set & SIGNAL_ALL_MASK;
    }
    err = micros_application_sigprocmask(pm_how, pm_mask, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    if (oldset != NULL) {
        *oldset = res.old_mask;
    }
    return 0;
}

int sigpending(sigset_t *set)
{
    struct micros_application_sigprocmask_result res = {0};
    enum micros_application_client_error err;
    sigset_t pending;

    if (set == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    pending = res.pending_mask & SIGNAL_ALL_MASK;
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->sigpending_hook != NULL) {
        pending |= micros_posix_pthread_hooks->sigpending_hook();
    }
    *set = pending;
    return 0;
}

int sigsuspend(const sigset_t *mask)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (mask == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_sigsuspend(*mask & SIGNAL_ALL_MASK, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return micros_posix_set_errno(
        res.result == PM_RESULT_INTERRUPTED ? EINTR : micros_posix_errno_from_pm(res.result)
    );
}

int sigtimedwait(
    const sigset_t *restrict set,
    siginfo_t *restrict info,
    const struct timespec *restrict timeout
)
{
    sigset_t wait_set;
    siginfo_t got = {0};

    if (set == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    if (timeout != NULL) {
        if (
            timeout->tv_sec < 0
            || timeout->tv_nsec < 0
            || timeout->tv_nsec >= 1000000000L
            || (uint64_t)timeout->tv_sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
            || (uint64_t)timeout->tv_sec * MICROS_CLOCK_NS_PER_SEC
                > (uint64_t)INT64_MAX - (uint64_t)timeout->tv_nsec
        ) {
            return micros_posix_set_errno(EINVAL);
        }
    }
    wait_set = *set & SIGNAL_ALL_MASK;
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->sigwait_hook != NULL) {
        int rc = micros_posix_pthread_hooks->sigwait_hook(wait_set, timeout != NULL, timeout, &got);

        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        if (info != NULL) {
            *info = got;
        }
        return got.si_signo;
    }
    {
        struct micros_application_sigwait_result res = {0};
        enum micros_application_client_error err = micros_application_sigtimedwait(
            wait_set,
            timeout != NULL,
            timeout != NULL ? (uint64_t)timeout->tv_sec : 0,
            timeout != NULL ? (uint64_t)timeout->tv_nsec : 0,
            &res
        );

        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
            return micros_posix_fail_pm(err, res.result);
        }
        got.si_signo = (int)res.signo;
        got.si_code = res.si_code;
        got.si_pid = (pid_t)res.si_pid;
        got.si_uid = (uid_t)res.si_uid;
        got.si_value.sival_ptr = (void *)(uintptr_t)res.si_value;
        if (info != NULL) {
            *info = got;
        }
        return got.si_signo;
    }
}

int sigwaitinfo(const sigset_t *restrict set, siginfo_t *restrict info)
{
    return sigtimedwait(set, info, NULL);
}

int sigwait(const sigset_t *restrict set, int *restrict sig)
{
    int saved_errno = errno;

    if (set == NULL || sig == NULL) {
        return EINVAL;
    }
    for (;;) {
        siginfo_t got = {0};
        int signo = sigtimedwait(set, &got, NULL);

        if (signo > 0) {
            *sig = signo;
            errno = saved_errno;
            return 0;
        }
        int err = errno;

        if (err == EINTR) {
            continue;
        }
        errno = saved_errno;
        return err != 0 ? err : EINVAL;
    }
}

int sigqueue(pid_t pid, int signo, const union sigval value)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (signo < 0 || signo >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    if (pid <= 0) {
        return micros_posix_set_errno(ESRCH);
    }
    err = micros_application_sigqueue(
        (uint64_t)pid,
        (uint32_t)signo,
        MICROS_SI_QUEUE,
        (uint64_t)(uintptr_t)value.sival_ptr,
        &res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int kill(pid_t pid, int sig)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (sig < 0 || sig >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    if (pid > 0) {
        err = micros_application_kill((uint64_t)pid, (uint32_t)sig, &res);
    } else if (pid == 0) {
        err = micros_application_kill_group(0, (uint32_t)sig, &res);
    } else if (pid == -1) {
        err = micros_application_kill_all((uint32_t)sig, &res);
    } else {
        uint64_t pgid = (uint64_t)(-(pid + 1)) + 1U;

        err = micros_application_kill_group(pgid, (uint32_t)sig, &res);
    }
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int killpg(pid_t pgrp, int sig)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (pgrp < 0 || sig < 0 || sig >= NSIG) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_kill_group((uint64_t)pgrp, (uint32_t)sig, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int raise(int sig)
{
    return kill(getpid(), sig);
}
