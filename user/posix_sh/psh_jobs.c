#include "user/posix_sh/psh_runtime.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t job_pending_traps[NSIG];

static void job_trap_handler(int signo)
{
    if (signo >= 1 && signo < NSIG) {
        job_pending_traps[signo] = 1;
    }
}

static void job_set_sig(int signo, void (*fn)(int))
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fn;
    (void)sigemptyset(&sa.sa_mask);
    (void)sigaction(signo, &sa, NULL);
}

void psh_jobs_init(struct psh_shell *sh)
{
    memset(sh->jobs, 0, sizeof(sh->jobs));
    sh->next_job_id = 1;
    sh->shell_pgid = getpgrp();
    sh->orig_fg_pgid = 0;
    memset(sh->traps, 0, sizeof(sh->traps));
    for (int i = 0; i < NSIG; ++i) {
        job_pending_traps[i] = 0;
    }
    if (sh->interactive) {
        job_set_sig(SIGINT, SIG_IGN);
        job_set_sig(SIGQUIT, SIG_IGN);
        job_set_sig(SIGTSTP, SIG_IGN);
        job_set_sig(SIGTTIN, SIG_IGN);
        job_set_sig(SIGTTOU, SIG_IGN);
        if (isatty(STDIN_FILENO)) {
            pid_t self = getpid();
            pid_t cur_fg = tcgetpgrp(STDIN_FILENO);

            if (cur_fg > 0) {
                sh->orig_fg_pgid = cur_fg;
            }
            if (sh->shell_pgid != self && setpgid(0, 0) == 0) {
                sh->shell_pgid = self;
            }
            (void)tcsetpgrp(STDIN_FILENO, sh->shell_pgid);
        }
    }
}

void psh_jobs_reap_hdocs(struct psh_shell *sh, bool exiting)
{
    size_t keep = 0;
    bool has_bg = false;

    if (exiting) {
        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && !sh->jobs[i].done) {
                has_bg = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < sh->exec_hdoc_count; ++i) {
        pid_t pid = sh->exec_hdocs[i].pid;
        int fd = sh->exec_hdocs[i].fd;
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);

        if (r == pid || (r < 0 && errno == ECHILD)) {
            continue;
        }
        if (exiting) {
            if (fd >= 0 && fd != STDOUT_FILENO && fd != STDERR_FILENO) {
                (void)close(fd);
            }
            if (!has_bg) {
                (void)kill(pid, SIGTERM);
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
                }
                continue;
            }
        }
        sh->exec_hdocs[keep++] = sh->exec_hdocs[i];
    }
    sh->exec_hdoc_count = keep;
}

void psh_jobs_free(struct psh_shell *sh)
{
    psh_jobs_reap_hdocs(sh, true);
    if (
        sh->interactive
        && sh->orig_fg_pgid > 0
        && sh->orig_fg_pgid != sh->shell_pgid
        && isatty(STDIN_FILENO)
    ) {
        (void)tcsetpgrp(STDIN_FILENO, sh->orig_fg_pgid);
    }
    for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
        free(sh->jobs[i].command);
        sh->jobs[i].command = NULL;
        sh->jobs[i].active = false;
    }
    for (int i = 0; i < NSIG; ++i) {
        free(sh->traps[i]);
        sh->traps[i] = NULL;
    }
}

void psh_jobs_prepare_child(struct psh_shell *sh, bool is_bg_non_interactive)
{
    if (sh->interactive) {
        job_set_sig(SIGINT, SIG_DFL);
        job_set_sig(SIGQUIT, SIG_DFL);
        job_set_sig(SIGTSTP, SIG_DFL);
        job_set_sig(SIGTTIN, SIG_DFL);
        job_set_sig(SIGTTOU, SIG_DFL);
    } else if (is_bg_non_interactive) {
        job_set_sig(SIGINT, SIG_IGN);
        job_set_sig(SIGQUIT, SIG_IGN);
    }
    /* POSIX 2.12: subshells clear EXIT trap and caught (non-ignored) signal traps. */
    free(sh->traps[0]);
    sh->traps[0] = NULL;
    for (int i = 1; i < NSIG; ++i) {
        job_pending_traps[i] = 0;
        if (sh->traps[i] != NULL && sh->traps[i][0] != '\0') {
            if (i != SIGKILL && i != SIGSTOP) {
                job_set_sig(i, SIG_DFL);
            }
            free(sh->traps[i]);
            sh->traps[i] = NULL;
        }
    }
    for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
        free(sh->jobs[i].command);
        memset(&sh->jobs[i], 0, sizeof(sh->jobs[i]));
    }
    sh->exec_hdoc_count = 0;
    sh->interactive = false;
    sh->orig_fg_pgid = 0;
    sh->func_depth = 0;
    sh->dot_depth = 0;
    sh->loop_depth = 0;
    sh->return_requested = false;
    sh->return_code = 0;
    sh->break_count = 0;
    sh->continue_count = 0;
}

int psh_status_from_wait(int wstatus)
{
    if (WIFEXITED(wstatus)) {
        return WEXITSTATUS(wstatus);
    }
    if (WIFSIGNALED(wstatus)) {
        return 128 + WTERMSIG(wstatus);
    }
    if (WIFSTOPPED(wstatus)) {
        return 128 + WSTOPSIG(wstatus);
    }
    return 0;
}

int psh_job_add(struct psh_shell *sh, pid_t pgid, pid_t pid, const char *cmd)
{
    for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
        if (!sh->jobs[i].active) {
            sh->jobs[i].active = true;
            sh->jobs[i].id = sh->next_job_id++;
            sh->jobs[i].pgid = pgid;
            sh->jobs[i].pid = pid;
            sh->jobs[i].stopped = false;
            sh->jobs[i].done = false;
            sh->jobs[i].status = 0;
            sh->jobs[i].command = strdup(cmd != NULL ? cmd : "job");
            return sh->jobs[i].id;
        }
    }
    return -1;
}

static void job_clear_slot(struct psh_job *j)
{
    free(j->command);
    memset(j, 0, sizeof(*j));
}

void psh_jobs_reap_nonblocking(struct psh_shell *sh, bool print_done)
{
    psh_jobs_reap_hdocs(sh, false);
    for (;;) {
        int st = 0;
        pid_t pid = waitpid(-1, &st, WNOHANG | WUNTRACED);

        if (pid <= 0) {
            break;
        }
        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && sh->jobs[i].pid == pid) {
                if (WIFSTOPPED(st)) {
                    sh->jobs[i].stopped = true;
                    sh->jobs[i].status = psh_status_from_wait(st);
                } else {
                    sh->jobs[i].done = true;
                    sh->jobs[i].stopped = false;
                    sh->jobs[i].status = psh_status_from_wait(st);
                    if (print_done) {
                        (void)printf("[%d] Done %s\n", sh->jobs[i].id, sh->jobs[i].command != NULL ? sh->jobs[i].command : "");
                        job_clear_slot(&sh->jobs[i]);
                    }
                }
                break;
            }
        }
    }
}

int psh_job_wait_foreground(struct psh_shell *sh, pid_t pgid, pid_t last_pid, const char *cmd)
{
    int final_status = 0;
    bool stopped = false;

    if (sh->interactive && isatty(STDIN_FILENO) && pgid > 0) {
        (void)tcsetpgrp(STDIN_FILENO, pgid);
    }
    for (;;) {
        int st = 0;
        pid_t r = waitpid(pgid > 0 ? -pgid : last_pid, &st, sh->interactive ? WUNTRACED : 0);

        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (WIFSTOPPED(st)) {
            final_status = psh_status_from_wait(st);
            stopped = true;
            break;
        }
        if (r == last_pid) {
            final_status = psh_status_from_wait(st);
        }
    }
    if (sh->interactive && isatty(STDIN_FILENO)) {
        (void)tcsetpgrp(STDIN_FILENO, sh->shell_pgid);
    }
    if (stopped) {
        int jid = psh_job_add(sh, pgid, last_pid, cmd);

        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && sh->jobs[i].id == jid) {
                sh->jobs[i].stopped = true;
                sh->jobs[i].status = final_status;
                break;
            }
        }
    }
    return final_status;
}

int psh_job_wait_pid(struct psh_shell *sh, pid_t target_pid)
{
    for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
        if (sh->jobs[i].active && sh->jobs[i].pid == target_pid && sh->jobs[i].done) {
            int st = sh->jobs[i].status;

            job_clear_slot(&sh->jobs[i]);
            return st;
        }
    }
    for (;;) {
        int st = 0;
        pid_t r = waitpid(target_pid, &st, 0);

        if (r < 0) {
            if (errno == EINTR) {
                psh_trap_run_pending(sh);
                continue;
            }
            return 127;
        }
        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && sh->jobs[i].pid == r) {
                job_clear_slot(&sh->jobs[i]);
                break;
            }
        }
        return psh_status_from_wait(st);
    }
}

struct psh_job *psh_job_find(struct psh_shell *sh, const char *spec)
{
    int want_id = -1;

    if (spec == NULL || spec[0] == '\0' || strcmp(spec, "%") == 0 || strcmp(spec, "%%") == 0 || strcmp(spec, "%+") == 0) {
        struct psh_job *latest = NULL;

        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && (latest == NULL || sh->jobs[i].id > latest->id)) {
                latest = &sh->jobs[i];
            }
        }
        return latest;
    }
    if (spec[0] == '%') {
        want_id = atoi(spec + 1);
    } else {
        want_id = atoi(spec);
    }
    for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
        if (sh->jobs[i].active && sh->jobs[i].id == want_id) {
            return &sh->jobs[i];
        }
    }
    return NULL;
}

int psh_parse_signal_spec(const char *spec)
{
    static const struct {
        const char *name;
        int num;
    } sigs[] = {
        {"EXIT", 0}, {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT},
        {"ILL", SIGILL}, {"TRAP", SIGTRAP}, {"ABRT", SIGABRT}, {"BUS", SIGBUS},
        {"FPE", SIGFPE}, {"KILL", SIGKILL}, {"USR1", SIGUSR1}, {"SEGV", SIGSEGV},
        {"USR2", SIGUSR2}, {"PIPE", SIGPIPE}, {"ALRM", SIGALRM}, {"TERM", SIGTERM},
        {"CHLD", SIGCHLD}, {"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP},
        {"TTIN", SIGTTIN}, {"TTOU", SIGTTOU}, {"URG", SIGURG},
        {"XCPU", SIGXCPU}, {"XFSZ", SIGXFSZ}, {"VTALRM", SIGVTALRM},
        {"PROF", SIGPROF}, {"WINCH", SIGWINCH}, {"SYS", SIGSYS},
    };
    const char *p = spec;

    if (spec == NULL || spec[0] == '\0') {
        return -1;
    }
    if (isdigit((unsigned char)spec[0])) {
        char *end = NULL;
        long v = strtol(spec, &end, 10);

        if (end == spec || *end != '\0' || v < 0 || v >= NSIG) {
            return -1;
        }
        return (int)v;
    }
    if (strncasecmp(p, "SIG", 3) == 0) {
        p += 3;
    }
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i) {
        if (strcasecmp(p, sigs[i].name) == 0) {
            return sigs[i].num;
        }
    }
    return -1;
}

int psh_trap_set(struct psh_shell *sh, const char *sig_spec, const char *action)
{
    int sig = psh_parse_signal_spec(sig_spec);

    if (sig < 0 || sig >= NSIG) {
        (void)fprintf(stderr, "sh: trap: %s: invalid signal\n", sig_spec);
        return 1;
    }
    free(sh->traps[sig]);
    sh->traps[sig] = NULL;
    if (action == NULL || strcmp(action, "-") == 0) {
        if (sig > 0 && sig != SIGKILL && sig != SIGSTOP) {
            bool ign = sh->interactive
                && (sig == SIGINT || sig == SIGQUIT || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU);

            job_set_sig(sig, ign ? SIG_IGN : SIG_DFL);
        }
        return 0;
    }
    sh->traps[sig] = strdup(action);
    if (sh->traps[sig] == NULL) {
        return 1;
    }
    if (sig > 0 && sig != SIGKILL && sig != SIGSTOP) {
        job_set_sig(sig, action[0] == '\0' ? SIG_IGN : job_trap_handler);
    }
    return 0;
}

void psh_trap_run_pending(struct psh_shell *sh)
{
    if (sh->in_trap) {
        return;
    }
    for (int sig = 1; sig < NSIG; ++sig) {
        if (job_pending_traps[sig] != 0) {
            job_pending_traps[sig] = 0;
            if (sh->traps[sig] != NULL && sh->traps[sig][0] != '\0') {
                char *cmd = strdup(sh->traps[sig]);
                int saved = sh->last_status;

                if (cmd != NULL) {
                    sh->in_trap = true;
                    (void)psh_eval_string(sh, cmd);
                    sh->in_trap = false;
                    free(cmd);
                    if (!sh->exit_requested) {
                        sh->last_status = saved;
                    }
                }
            }
        }
    }
}

void psh_trap_run_exit(struct psh_shell *sh)
{
    if (sh->traps[0] != NULL && sh->traps[0][0] != '\0') {
        char *cmd = sh->traps[0];

        sh->traps[0] = NULL;
        sh->exit_requested = false;
        (void)psh_eval_string(sh, cmd);
        free(cmd);
    }
}
