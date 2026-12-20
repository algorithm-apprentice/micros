#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/signal.h"

static struct app_client client;

static volatile uint32_t hup_count;
static volatile uint32_t bg_sig_count;

static bool write_line(const char *text)
{
    size_t len = 0;
    enum vfs_result ignored;

    while (text[len] != '\0') {
        ++len;
    }
    return app_write_all(&client, 1, (const uint8_t *)text, len, &ignored)
        == APP_CLIENT_OK
        && ignored == VFS_RESULT_OK;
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

static void handle_hup(uint32_t signo, struct signal_frame *frame)
{
    (void)frame;
    if (signo == KSIGHUP) {
        ++hup_count;
    }
}

static void handle_bg_sig(uint32_t signo, struct signal_frame *frame)
{
    (void)frame;
    if (signo == KSIGINT || signo == KSIGTSTP || signo == KSIGQUIT) {
        ++bg_sig_count;
    }
}

static bool check_pgid_and_sid(void)
{
    struct app_pm_result pm;
    struct app_vfs_result vr;
    uint32_t r0;
    uint32_t w0;
    uint32_t r1;
    uint32_t w1;
    uint64_t child_pid;

    /* 1. Verify initial inherited pgid=1, sid=1, tcgetpgrp(0)=1. */
    if (
        app_getpgid(0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != 1
        || app_getsid(0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != 1
        || app_tcgetpgrp(0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != 1
    ) {
        return false;
    }

    /* 2. Parent sets childA's pgid to childA before childA execs. */
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_close(w0, &vr);
        (void)app_read(&client, r0, 1, &vr);
        if (
            app_getpgid(0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.pid != micros_application_pid
        ) {
            micros_application_exit(11);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)app_close(r0, &vr);
    if (
        app_setpgid(child_pid, child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_getpgid(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != child_pid
        || app_write(&client, w0, (const uint8_t *)"G", 1, &vr)
            != APP_CLIENT_OK
        || app_close(w0, &vr) != APP_CLIENT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 3. ChildB execs /sbin/jobtest exec_hold -> parent setpgid(childB, childB) returns ACCESS! */
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r1 = vr.descriptor;
    w1 = vr.mode;
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"jobtest", "exec_hold"};
        static const char *const envp[] = {"PATH=/bin:/sbin"};

        (void)app_close(r0, &vr);
        (void)app_close(w1, &vr);
        if (
            app_dup2(w0, 4, 0, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || app_dup2(r1, 5, 0, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
        ) {
            micros_application_exit(21);
        }
        if (w0 != 4) {
            (void)app_close(w0, &vr);
        }
        if (r1 != 5) {
            (void)app_close(r1, &vr);
        }
        (void)app_exec(&client, "/sbin/jobtest", argv, 2, envp, 1, &pm);
        micros_application_exit(22);
    }
    child_pid = pm.pid;
    (void)app_close(w0, &vr);
    (void)app_close(r1, &vr);
    if (
        app_read(&client, r0, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || client.page[0] != 'E'
        || app_setpgid(child_pid, child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_ACCESS
        || app_write(&client, w1, (const uint8_t *)"X", 1, &vr)
            != APP_CLIENT_OK
        || app_close(r0, &vr) != APP_CLIENT_OK
        || app_close(w1, &vr) != APP_CLIENT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 4. setsid() rejected for pgrp leader (STATE); succeeds for non-leader grandchild,
     * creating a new session detached from /dev/console (tcgetpgrp -> NOT_TTY). */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t gc_pid;

        if (
            app_setpgid(0, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_setsid(&pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_STATE
            || app_fork(&pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
        ) {
            micros_application_exit(31);
        }
        if (pm.pid == 0) {
            if (
                app_setsid(&pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_OK
                || pm.pid != micros_application_pid
                || app_getsid(0, &pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_OK
                || pm.pid != micros_application_pid
                || app_getpgid(0, &pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_OK
                || pm.pid != micros_application_pid
                || app_tcgetpgrp(0, &pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_NOT_TTY
            ) {
                micros_application_exit(32);
            }
            micros_application_exit(0);
        }
        gc_pid = pm.pid;
        if (
            app_wait(gc_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.exit_kind != PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            micros_application_exit(33);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }
    return write_line("MICROS_JOB_PGID_SID_PASS\n");
}

static bool check_tc_and_pgid_wait_kill(void)
{
    struct app_pm_result pm;
    struct app_vfs_result vr;
    struct app_sigaction_result sa;
    uint32_t r0;
    uint32_t w0;
    uint64_t pgrp;
    uint64_t c1;
    uint64_t c2;

    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;

    /* 1. tcgetpgrp error checks: closed fd -> DESCRIPTOR, pipe -> NOT_TTY. */
    if (
        app_tcgetpgrp(9, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_DESCRIPTOR
        || app_tcgetpgrp(r0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_NOT_TTY
    ) {
        return false;
    }

    /* 2. Fork c1 into its own background pgrp; c1 calls tcsetpgrp -> stops with SIGTTOU!
     * Also fork c2 into c1's pgrp; verify tcsetpgrp(0, pgrp), wait_pgid(WUNTRACED),
     * kill_group(pgrp, SIGKILL), and wait_pgid reaping both children! */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_close(w0, &vr);
        if (
            app_setpgid(0, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_tcsetpgrp(0, micros_application_pid, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_INTERRUPTED
        ) {
            micros_application_exit(41);
        }
        (void)app_read(&client, r0, 1, &vr);
        micros_application_exit(42);
    }
    c1 = pm.pid;
    pgrp = c1;
    if (
        app_setpgid(c1, pgrp, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait_pgid(pgrp, PM_WAIT_UNTRACED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != c1
        || pm.exit_kind != PM_EXIT_STOPPED
        || pm.exit_code != KSIGTTOU
    ) {
        return false;
    }
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_close(w0, &vr);
        (void)app_read(&client, r0, 1, &vr);
        micros_application_exit(43);
    }
    c2 = pm.pid;
    if (
        app_setpgid(c2, pgrp, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        /* Ignore SIGTTOU in shell-like parent so we can switch fg to pgrp and back to 1. */
        || app_sigaction(KSIGTTOU, KSIG_IGN, NULL, 0, 0, &sa)
            != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || app_tcsetpgrp(0, pgrp, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_tcgetpgrp(0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != pgrp
        || app_tcsetpgrp(0, 1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_kill_group(pgrp, KSIGKILL, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    {
        bool saw_c1 = false;
        bool saw_c2 = false;

        for (uint32_t i = 0; i < 2U; ++i) {
            if (
                app_wait_pgid(pgrp, 0, &pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_OK
                || pm.exit_kind != PM_EXIT_SIGNALED
                || pm.exit_code != KSIGKILL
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
            || app_wait_pgid(pgrp, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_NO_CHILD
            || app_close(r0, &vr) != APP_CLIENT_OK
            || app_close(w0, &vr) != APP_CLIENT_OK
        ) {
            return false;
        }
    }
    return write_line("MICROS_JOB_TC_AND_PGID_WAIT_KILL_PASS\n");
}

static bool check_bg_ttin_and_orphan(void)
{
    struct app_pm_result pm;
    struct app_vfs_result vr;
    struct app_sigaction_result sa;
    uint32_t r_done;
    uint32_t w_done;
    uint64_t subshell_pid;

    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r_done = vr.descriptor;
    w_done = vr.mode;

    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t worker_pid;

        (void)app_close(r_done, &vr);
        if (
            app_setpgid(0, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_fork(&pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
        ) {
            micros_application_exit(51);
        }
        if (pm.pid == 0) {
            hup_count = 0;
            if (
                app_setpgid(0, 0, &pm) != APP_CLIENT_OK
                || pm.result != PM_RESULT_OK
                || app_sigaction(
                    KSIGHUP, KSIG_CATCH, handle_hup, 0, 0, &sa
                ) != APP_CLIENT_OK
                || sa.result != PM_RESULT_OK
            ) {
                micros_application_exit(52);
            }
            /* Non-orphaned background read -> stops with SIGTTIN and returns INTERRUPTED;
             * when subshell exits, PM orphans our pgrp and delivers SIGHUP + SIGCONT! */
            if (
                app_read(&client, 0, 1, &vr) != APP_CLIENT_OK
                || vr.result != VFS_RESULT_INTERRUPTED
                || hup_count != 1
            ) {
                micros_application_exit(53);
            }
            /* Now orphaned -> background console read must fail immediately with EIO! */
            if (
                app_read(&client, 0, 1, &vr) != APP_CLIENT_OK
                || vr.result != VFS_RESULT_IO
            ) {
                micros_application_exit(54);
            }
            (void)app_write(&client, w_done, (const uint8_t *)"O", 1, &vr);
            (void)app_close(w_done, &vr);
            micros_application_exit(0);
        }
        worker_pid = pm.pid;
        (void)app_close(w_done, &vr);
        /* Ensure worker is in pgid=worker_pid before wait_pgid, wait for SIGTTIN stop, then exit! */
        if (
            app_setpgid(worker_pid, worker_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait_pgid(worker_pid, PM_WAIT_UNTRACED, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.pid != worker_pid
            || pm.exit_kind != PM_EXIT_STOPPED
            || pm.exit_code != KSIGTTIN
        ) {
            micros_application_exit(55);
        }
        micros_application_exit(0);
    }
    subshell_pid = pm.pid;
    (void)app_close(w_done, &vr);
    if (
        app_wait(subshell_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
        /* Worker writes "O" after surviving SIGHUP+SIGCONT and observing orphaned EIO, then exits. */
        || app_read(&client, r_done, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || vr.count != 1
        || client.page[0] != 'O'
        /* Wait for pipe EOF confirming worker closed its write end during exit. */
        || app_read(&client, r_done, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || vr.count != 0
        || app_close(r_done, &vr) != APP_CLIENT_OK
    ) {
        return false;
    }
    return write_line("MICROS_JOB_TTIN_AND_ORPHAN_PASS\n");
}

static bool check_uart_ctrl_c_and_z(void)
{
    struct app_pm_result pm;
    struct app_vfs_result vr;
    struct app_sigaction_result sa;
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
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    bg_r = vr.descriptor;
    bg_w = vr.mode;
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    fg_r = vr.descriptor;
    fg_w = vr.mode;
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    sync_r = vr.descriptor;
    sync_w = vr.mode;
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    fg_ack_r = vr.descriptor;
    fg_ack_w = vr.mode;

    /* 1. Spawn background child in its own pgrp (must NOT receive Ctrl-Z / Ctrl-C!). */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        bg_sig_count = 0;
        (void)app_close(bg_w, &vr);
        (void)app_close(fg_r, &vr);
        (void)app_close(fg_w, &vr);
        (void)app_close(sync_r, &vr);
        (void)app_close(fg_ack_r, &vr);
        (void)app_close(fg_ack_w, &vr);
        if (
            app_setpgid(0, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_sigaction(
                KSIGINT, KSIG_CATCH, handle_bg_sig, 0, 0, &sa
            ) != APP_CLIENT_OK
            || app_sigaction(
                KSIGTSTP, KSIG_CATCH, handle_bg_sig, 0, 0, &sa
            ) != APP_CLIENT_OK
            || app_write(&client, sync_w, (const uint8_t *)"B", 1, &vr)
                != APP_CLIENT_OK
            || app_read(&client, bg_r, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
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
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_close(bg_r, &vr);
        (void)app_close(bg_w, &vr);
        (void)app_close(fg_w, &vr);
        (void)app_close(sync_r, &vr);
        (void)app_close(fg_ack_r, &vr);
        if (
            app_setpgid(0, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_write(&client, sync_w, (const uint8_t *)"F", 1, &vr)
                != APP_CLIENT_OK
        ) {
            micros_application_exit(62);
        }
        /* Step A: Wait for parent to grant foreground, then block in REAL console read(0).
         * Parent waits deterministically until stat("/") returns BUSY, stops us with SIGTSTP
         * (releasing VFS state->pending!), verifies console is unlocked, and resumes us with SIGCONT. */
        if (
            app_read(&client, fg_r, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || app_read(&client, 0, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_INTERRUPTED
            || app_write(&client, fg_ack_w, (const uint8_t *)"R", 1, &vr)
                != APP_CLIENT_OK
        ) {
            micros_application_exit(63);
        }
        /* Step B: Block on pipe while real hardware UART Ctrl-Z stops us, SIGCONT resumes us,
         * and real hardware UART Ctrl-C kills us with SIGINT. */
        (void)app_read(&client, fg_r, 1, &vr);
        micros_application_exit(64);
    }
    fg_pid = pm.pid;
    (void)app_close(bg_r, &vr);
    (void)app_close(fg_r, &vr);
    (void)app_close(sync_w, &vr);
    (void)app_close(fg_ack_w, &vr);

    /* Wait until both BG and FG have joined their own process groups. */
    if (
        app_read(&client, sync_r, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || vr.count != 1
        || app_read(&client, sync_r, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || vr.count != 1
        || app_close(sync_r, &vr) != APP_CLIENT_OK
        /* Give controlling terminal foreground to FG (pgid == fg_pid), release FG into read(0). */
        || app_tcsetpgrp(0, fg_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_write(&client, fg_w, (const uint8_t *)"G", 1, &vr)
            != APP_CLIENT_OK
    ) {
        return false;
    }
    /* Deterministically wait until FG is blocked in VFS console read(0) (holding state->pending). */
    for (;;) {
        if (app_stat(&client, "/", &vr) != APP_CLIENT_OK) {
            return false;
        }
        if (vr.result == VFS_RESULT_BUSY) {
            break;
        }
    }
    /* Stop FG while blocked in console read(0): VFS state->pending MUST be released immediately! */
    if (
        app_kill_group(fg_pid, KSIGTSTP, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait_pgid(fg_pid, PM_WAIT_UNTRACED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != PM_EXIT_STOPPED
        || pm.exit_code != KSIGTSTP
        || app_stat(&client, "/", &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || !write_line("MICROS_JOB_CONSOLE_UNLOCKED\n")
        /* Resume FG and verify its cancelled console read(0) returned INTERRUPTED! */
        || app_kill_group(fg_pid, KSIGCONT, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait_pgid(fg_pid, PM_WAIT_CONTINUED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != PM_EXIT_CONTINUED
        || pm.exit_code != KSIGCONT
        || app_read(&client, fg_ack_r, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || client.page[0] != 'R'
        || app_close(fg_ack_r, &vr) != APP_CLIENT_OK
        /* Now exercise real hardware UART Ctrl-Z (0x1a) and Ctrl-C (0x03)! */
        || !write_line("MICROS_JOB_SEND_CTRL_Z\n")
        || app_wait_pgid(fg_pid, PM_WAIT_UNTRACED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != PM_EXIT_STOPPED
        || pm.exit_code != KSIGTSTP
        || app_kill_group(fg_pid, KSIGCONT, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait_pgid(fg_pid, PM_WAIT_CONTINUED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != PM_EXIT_CONTINUED
        || pm.exit_code != KSIGCONT
        || !write_line("MICROS_JOB_SEND_CTRL_C\n")
        || app_wait_pgid(fg_pid, 0, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != fg_pid
        || pm.exit_kind != PM_EXIT_SIGNALED
        || pm.exit_code != KSIGINT
        /* Restore foreground pgrp to shell (pgid = 1) and finish BG cleanly. */
        || app_tcsetpgrp(0, 1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_write(&client, bg_w, (const uint8_t *)"D", 1, &vr)
            != APP_CLIENT_OK
        || app_close(bg_w, &vr) != APP_CLIENT_OK
        || app_close(fg_w, &vr) != APP_CLIENT_OK
        || app_wait(bg_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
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
        struct app_vfs_result vr;

        (void)app_write(&client, 4, (const uint8_t *)"E", 1, &vr);
        (void)app_read(&client, 5, 1, &vr);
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
