#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/signal.h"

static struct micros_application_client client;

static volatile uint32_t hup_count;
static volatile uint32_t bg_sig_count;

static bool write_line(const char *text)
{
    size_t len = 0;
    enum micros_vfs_result ignored;

    while (text[len] != '\0') {
        ++len;
    }
    return micros_application_write_all(&client, 1, (const uint8_t *)text, len, &ignored)
        == MICROS_APPLICATION_CLIENT_OK
        && ignored == MICROS_VFS_RESULT_OK;
}

static bool str_eq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static void handle_hup(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo == MICROS_SIGHUP) {
        ++hup_count;
    }
}

static void handle_bg_sig(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo == MICROS_SIGINT || signo == MICROS_SIGTSTP || signo == MICROS_SIGQUIT) {
        ++bg_sig_count;
    }
}

static bool check_pgid_and_sid(void)
{
    struct micros_application_pm_result pm;
    struct micros_application_vfs_result vr;
    uint32_t r0;
    uint32_t w0;
    uint32_t r1;
    uint32_t w1;
    uint64_t child_pid;

    /* 1. Verify initial inherited pgid=1, sid=1, tcgetpgrp(0)=1. */
    if (
        micros_application_getpgid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != 1
        || micros_application_getsid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != 1
        || micros_application_tcgetpgrp(0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != 1
    ) {
        return false;
    }

    /* 2. Parent sets childA's pgid to childA before childA execs. */
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(w0, &vr);
        (void)micros_application_read(&client, r0, 1, &vr);
        if (
            micros_application_getpgid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.pid != micros_application_pid
        ) {
            micros_application_exit(11);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)micros_application_close(r0, &vr);
    if (
        micros_application_setpgid(child_pid, child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_getpgid(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != child_pid
        || micros_application_write(&client, w0, (const uint8_t *)"G", 1, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(w0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 3. ChildB execs /sbin/jobtest exec_hold -> parent setpgid(childB, childB) returns ACCESS! */
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r1 = vr.descriptor;
    w1 = vr.mode;
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"jobtest", "exec_hold"};
        static const char *const envp[] = {"PATH=/bin:/sbin"};

        (void)micros_application_close(r0, &vr);
        (void)micros_application_close(w1, &vr);
        if (
            micros_application_dup2(w0, 4, 0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_dup2(r1, 5, 0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
        ) {
            micros_application_exit(21);
        }
        if (w0 != 4) {
            (void)micros_application_close(w0, &vr);
        }
        if (r1 != 5) {
            (void)micros_application_close(r1, &vr);
        }
        (void)micros_application_exec(&client, "/sbin/jobtest", argv, 2, envp, 1, &pm);
        micros_application_exit(22);
    }
    child_pid = pm.pid;
    (void)micros_application_close(w0, &vr);
    (void)micros_application_close(r1, &vr);
    if (
        micros_application_read(&client, r0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || client.page[0] != 'E'
        || micros_application_setpgid(child_pid, child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_ACCESS
        || micros_application_write(&client, w1, (const uint8_t *)"X", 1, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(r0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(w1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 4. setsid() rejected for pgrp leader (STATE); succeeds for non-leader grandchild,
     * creating a new session detached from /dev/console (tcgetpgrp -> NOT_TTY). */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t gc_pid;

        if (
            micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setsid(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_STATE
            || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(31);
        }
        if (pm.pid == 0) {
            if (
                micros_application_setsid(&pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_OK
                || pm.pid != micros_application_pid
                || micros_application_getsid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_OK
                || pm.pid != micros_application_pid
                || micros_application_getpgid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_OK
                || pm.pid != micros_application_pid
                || micros_application_tcgetpgrp(0, &pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_NOT_TTY
            ) {
                micros_application_exit(32);
            }
            micros_application_exit(0);
        }
        gc_pid = pm.pid;
        if (
            micros_application_wait(gc_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            micros_application_exit(33);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }
    return write_line("MICROS_JOB_PGID_SID_PASS\n");
}

static bool check_tc_and_pgid_wait_kill(void)
{
    struct micros_application_pm_result pm;
    struct micros_application_vfs_result vr;
    struct micros_application_sigaction_result sa;
    uint32_t r0;
    uint32_t w0;
    uint64_t pgrp;
    uint64_t c1;
    uint64_t c2;

    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;

    /* 1. tcgetpgrp error checks: closed fd -> DESCRIPTOR, pipe -> NOT_TTY. */
    if (
        micros_application_tcgetpgrp(9, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_DESCRIPTOR
        || micros_application_tcgetpgrp(r0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_NOT_TTY
    ) {
        return false;
    }

    /* 2. Fork c1 into its own background pgrp; c1 calls tcsetpgrp -> stops with SIGTTOU!
     * Also fork c2 into c1's pgrp; verify tcsetpgrp(0, pgrp), wait_pgid(WUNTRACED),
     * kill_group(pgrp, SIGKILL), and wait_pgid reaping both children! */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(w0, &vr);
        if (
            micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_tcsetpgrp(0, micros_application_pid, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_INTERRUPTED
        ) {
            micros_application_exit(41);
        }
        (void)micros_application_read(&client, r0, 1, &vr);
        micros_application_exit(42);
    }
    c1 = pm.pid;
    pgrp = c1;
    if (
        micros_application_setpgid(c1, pgrp, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait_pgid(pgrp, MICROS_PM_WAIT_UNTRACED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != c1
        || pm.exit_kind != MICROS_PM_EXIT_STOPPED
        || pm.exit_code != MICROS_SIGTTOU
    ) {
        return false;
    }
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(w0, &vr);
        (void)micros_application_read(&client, r0, 1, &vr);
        micros_application_exit(43);
    }
    c2 = pm.pid;
    if (
        micros_application_setpgid(c2, pgrp, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        /* Ignore SIGTTOU in shell-like parent so we can switch fg to pgrp and back to 1. */
        || micros_application_sigaction(MICROS_SIGTTOU, MICROS_SIG_IGN, NULL, 0, 0, &sa)
            != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || micros_application_tcsetpgrp(0, pgrp, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_tcgetpgrp(0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != pgrp
        || micros_application_tcsetpgrp(0, 1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_kill_group(pgrp, MICROS_SIGKILL, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    {
        bool saw_c1 = false;
        bool saw_c2 = false;

        for (uint32_t i = 0; i < 2U; ++i) {
            if (
                micros_application_wait_pgid(pgrp, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_OK
                || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
                || pm.exit_code != MICROS_SIGKILL
            ) {
                return false;
            }
            if (pm.pid == c1) {
                saw_c1 = true;
            } else if (pm.pid == c2) {
                saw_c2 = true;
            }
        }
        if (
            !saw_c1 || !saw_c2
            || micros_application_wait_pgid(pgrp, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_NO_CHILD
            || micros_application_close(r0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_close(w0, &vr) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return false;
        }
    }
    return write_line("MICROS_JOB_TC_AND_PGID_WAIT_KILL_PASS\n");
}

static bool check_bg_ttin_and_orphan(void)
{
    struct micros_application_pm_result pm;
    struct micros_application_vfs_result vr;
    struct micros_application_sigaction_result sa;
    uint32_t r_done;
    uint32_t w_done;
    uint64_t subshell_pid;

    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r_done = vr.descriptor;
    w_done = vr.mode;

    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t worker_pid;

        (void)micros_application_close(r_done, &vr);
        if (
            micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(51);
        }
        if (pm.pid == 0) {
            hup_count = 0;
            if (
                micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
                || pm.result != MICROS_PM_RESULT_OK
                || micros_application_sigaction(
                    MICROS_SIGHUP, MICROS_SIG_CATCH, handle_hup, 0, 0, &sa
                ) != MICROS_APPLICATION_CLIENT_OK
                || sa.result != MICROS_PM_RESULT_OK
            ) {
                micros_application_exit(52);
            }
            /* Non-orphaned background read -> stops with SIGTTIN and returns INTERRUPTED;
             * when subshell exits, PM orphans our pgrp and delivers SIGHUP + SIGCONT! */
            if (
                micros_application_read(&client, 0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
                || vr.result != MICROS_VFS_RESULT_INTERRUPTED
                || hup_count != 1
            ) {
                micros_application_exit(53);
            }
            /* Now orphaned -> background console read must fail immediately with EIO! */
            if (
                micros_application_read(&client, 0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
                || vr.result != MICROS_VFS_RESULT_IO
            ) {
                micros_application_exit(54);
            }
            (void)micros_application_write(&client, w_done, (const uint8_t *)"O", 1, &vr);
            (void)micros_application_close(w_done, &vr);
            micros_application_exit(0);
        }
        worker_pid = pm.pid;
        (void)micros_application_close(w_done, &vr);
        /* Ensure worker is in pgid=worker_pid before wait_pgid, wait for SIGTTIN stop, then exit! */
        if (
            micros_application_setpgid(worker_pid, worker_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait_pgid(worker_pid, MICROS_PM_WAIT_UNTRACED, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.pid != worker_pid
            || pm.exit_kind != MICROS_PM_EXIT_STOPPED
            || pm.exit_code != MICROS_SIGTTIN
        ) {
            micros_application_exit(55);
        }
        micros_application_exit(0);
    }
    subshell_pid = pm.pid;
    (void)micros_application_close(w_done, &vr);
    if (
        micros_application_wait(subshell_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        /* Worker writes "O" after surviving SIGHUP+SIGCONT and observing orphaned EIO, then exits. */
        || micros_application_read(&client, r_done, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.count != 1
        || client.page[0] != 'O'
        /* Wait for pipe EOF confirming worker closed its write end during exit. */
        || micros_application_read(&client, r_done, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.count != 0
        || micros_application_close(r_done, &vr) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    return write_line("MICROS_JOB_TTIN_AND_ORPHAN_PASS\n");
}

static bool check_uart_ctrl_c_and_z(void)
{
    struct micros_application_pm_result pm;
    struct micros_application_vfs_result vr;
    struct micros_application_sigaction_result sa;
    uint32_t bg_r;
    uint32_t bg_w;
    uint32_t fg_r;
    uint32_t fg_w;
    uint32_t sync_r;
    uint32_t sync_w;
    uint32_t fg_ack_r;
    uint32_t fg_ack_w;
    uint64_t bg_pid;
    uint64_t fg_pid;

    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    bg_r = vr.descriptor;
    bg_w = vr.mode;
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fg_r = vr.descriptor;
    fg_w = vr.mode;
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    sync_r = vr.descriptor;
    sync_w = vr.mode;
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fg_ack_r = vr.descriptor;
    fg_ack_w = vr.mode;

    /* 1. Spawn background child in its own pgrp (must NOT receive Ctrl-Z / Ctrl-C!). */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        bg_sig_count = 0;
        (void)micros_application_close(bg_w, &vr);
        (void)micros_application_close(fg_r, &vr);
        (void)micros_application_close(fg_w, &vr);
        (void)micros_application_close(sync_r, &vr);
        (void)micros_application_close(fg_ack_r, &vr);
        (void)micros_application_close(fg_ack_w, &vr);
        if (
            micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_sigaction(
                MICROS_SIGINT, MICROS_SIG_CATCH, handle_bg_sig, 0, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_sigaction(
                MICROS_SIGTSTP, MICROS_SIG_CATCH, handle_bg_sig, 0, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_write(&client, sync_w, (const uint8_t *)"B", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || micros_application_read(&client, bg_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || client.page[0] != 'D'
            || bg_sig_count != 0
        ) {
            micros_application_exit(61);
        }
        micros_application_exit(0);
    }
    bg_pid = pm.pid;

    /* 2. Spawn foreground child in its own pgrp (receives real UART Ctrl-Z then Ctrl-C!). */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(bg_r, &vr);
        (void)micros_application_close(bg_w, &vr);
        (void)micros_application_close(fg_w, &vr);
        (void)micros_application_close(sync_r, &vr);
        (void)micros_application_close(fg_ack_r, &vr);
        if (
            micros_application_setpgid(0, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_write(&client, sync_w, (const uint8_t *)"F", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            micros_application_exit(62);
        }
        /* Step A: Wait for parent to grant foreground, then block in REAL console read(0).
         * Parent waits deterministically until stat("/") returns BUSY, stops us with SIGTSTP
         * (releasing VFS state->pending!), verifies console is unlocked, and resumes us with SIGCONT. */
        if (
            micros_application_read(&client, fg_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_read(&client, 0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_INTERRUPTED
            || micros_application_write(&client, fg_ack_w, (const uint8_t *)"R", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            micros_application_exit(63);
        }
        /* Step B: Block on pipe while real hardware UART Ctrl-Z stops us, SIGCONT resumes us,
         * and real hardware UART Ctrl-C kills us with SIGINT. */
        (void)micros_application_read(&client, fg_r, 1, &vr);
        micros_application_exit(64);
    }
    fg_pid = pm.pid;
    (void)micros_application_close(bg_r, &vr);
    (void)micros_application_close(fg_r, &vr);
    (void)micros_application_close(sync_w, &vr);
    (void)micros_application_close(fg_ack_w, &vr);

    /* Wait until both BG and FG have joined their own process groups. */
    if (
        micros_application_read(&client, sync_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.count != 1
        || micros_application_read(&client, sync_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.count != 1
        || micros_application_close(sync_r, &vr) != MICROS_APPLICATION_CLIENT_OK
        /* Give controlling terminal foreground to FG (pgid == fg_pid), release FG into read(0). */
        || micros_application_tcsetpgrp(0, fg_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_write(&client, fg_w, (const uint8_t *)"G", 1, &vr)
            != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    /* Deterministically wait until FG is blocked in VFS console read(0) (holding state->pending). */
    for (;;) {
        if (micros_application_stat(&client, "/", &vr) != MICROS_APPLICATION_CLIENT_OK) {
            return false;
        }
        if (vr.result == MICROS_VFS_RESULT_BUSY) {
            break;
        }
    }
    /* Stop FG while blocked in console read(0): VFS state->pending MUST be released immediately! */
    if (
        micros_application_kill_group(fg_pid, MICROS_SIGTSTP, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait_pgid(fg_pid, MICROS_PM_WAIT_UNTRACED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != MICROS_PM_EXIT_STOPPED
        || pm.exit_code != MICROS_SIGTSTP
        || micros_application_stat(&client, "/", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || !write_line("MICROS_JOB_CONSOLE_UNLOCKED\n")
        /* Resume FG and verify its cancelled console read(0) returned INTERRUPTED! */
        || micros_application_kill_group(fg_pid, MICROS_SIGCONT, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait_pgid(fg_pid, MICROS_PM_WAIT_CONTINUED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != MICROS_PM_EXIT_CONTINUED
        || pm.exit_code != MICROS_SIGCONT
        || micros_application_read(&client, fg_ack_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || client.page[0] != 'R'
        || micros_application_close(fg_ack_r, &vr) != MICROS_APPLICATION_CLIENT_OK
        /* Now exercise real hardware UART Ctrl-Z (0x1a) and Ctrl-C (0x03)! */
        || !write_line("MICROS_JOB_SEND_CTRL_Z\n")
        || micros_application_wait_pgid(fg_pid, MICROS_PM_WAIT_UNTRACED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != MICROS_PM_EXIT_STOPPED
        || pm.exit_code != MICROS_SIGTSTP
        || micros_application_kill_group(fg_pid, MICROS_SIGCONT, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait_pgid(fg_pid, MICROS_PM_WAIT_CONTINUED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != MICROS_PM_EXIT_CONTINUED
        || pm.exit_code != MICROS_SIGCONT
        || !write_line("MICROS_JOB_SEND_CTRL_C\n")
        || micros_application_wait_pgid(fg_pid, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
        || pm.exit_code != MICROS_SIGINT
        /* Restore foreground pgrp to shell (pgid = 1) and finish BG cleanly. */
        || micros_application_tcsetpgrp(0, 1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_write(&client, bg_w, (const uint8_t *)"D", 1, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(bg_w, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(fg_w, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_wait(bg_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }
    return write_line("MICROS_JOB_UART_CTRL_C_Z_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    if (argc == 2 && str_eq(argv[1], "exec_hold")) {
        struct micros_application_vfs_result vr;

        (void)micros_application_write(&client, 4, (const uint8_t *)"E", 1, &vr);
        (void)micros_application_read(&client, 5, 1, &vr);
        return 0;
    }
    if (
        !check_pgid_and_sid()
        || !check_tc_and_pgid_wait_kill()
        || !check_bg_ttin_and_orphan()
        || !check_uart_ctrl_c_and_z()
    ) {
        (void)write_line("MICROS_JOB_CONTROL_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}
