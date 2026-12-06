#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/signal.h"

static struct micros_application_client client;

static volatile uint32_t usr1_count;
static volatile uint32_t usr2_count;
static volatile uint32_t chld_count;
static volatile uint32_t nested_order;
static volatile bool trigger_nested_usr2;
static volatile uint32_t caught_sigill;
static volatile uint32_t caught_sigsegv;
static volatile uint64_t segv_page_va;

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

static void handle_usr1(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo != MICROS_SIGUSR1) {
        return;
    }
    ++usr1_count;
    if (trigger_nested_usr2) {
        struct micros_application_pm_result pm_res;

        trigger_nested_usr2 = false;
        nested_order = nested_order * 10U + 1U;
        if (
            micros_application_kill(0, MICROS_SIGUSR2, &pm_res) == MICROS_APPLICATION_CLIENT_OK
            && pm_res.result == MICROS_PM_RESULT_OK
        ) {
            nested_order = nested_order * 10U + 3U;
        }
    }
}

static void handle_usr2(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo != MICROS_SIGUSR2) {
        return;
    }
    ++usr2_count;
    nested_order = nested_order * 10U + 2U;
}

static void handle_chld(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo == MICROS_SIGCHLD) {
        ++chld_count;
    }
}

static void handle_sigill(uint32_t signo, struct micros_signal_frame *frame)
{
    if (signo == MICROS_SIGILL && frame != NULL) {
        caught_sigill = 1;
        /* Skip the 2-byte compressed c.unimp instruction. */
        frame->saved_context.sepc += 2;
    }
}

static void handle_sigsegv(uint32_t signo, struct micros_signal_frame *frame)
{
    struct micros_application_vm_result vm_res;

    if (signo == MICROS_SIGSEGV && frame != NULL && segv_page_va != 0) {
        if (
            micros_application_mprotect(
                segv_page_va, 4096, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &vm_res
            ) == MICROS_APPLICATION_CLIENT_OK
            && vm_res.result == MICROS_VM_USER_RESULT_OK
        ) {
            caught_sigsegv = 1;
        }
    }
}

static bool check_basic_masks_nested_and_suspend(void)
{
    struct micros_application_sigaction_result sa;
    struct micros_application_sigprocmask_result sm;
    struct micros_application_pm_result pm;
    uint64_t parent_pid = micros_application_pid;

    /* 1. Reject catching SIGKILL / SIGSTOP. */
    if (
        micros_application_sigaction(
            MICROS_SIGKILL, MICROS_SIG_CATCH, handle_usr1, 0, 0, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_MALFORMED
        || micros_application_sigaction(
            MICROS_SIGSTOP, MICROS_SIG_IGN, NULL, 0, 0, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_MALFORMED
    ) {
        return false;
    }

    /* 2. Install SIGUSR1 with SA_RESETHAND, raise self, verify handler ran and reset to SIG_DFL. */
    usr1_count = 0;
    if (
        micros_application_sigaction(
            MICROS_SIGUSR1, MICROS_SIG_CATCH, handle_usr1, 0, MICROS_SA_RESETHAND, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || sa.disposition != MICROS_SIG_DFL
        || micros_application_kill(0, MICROS_SIGUSR1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || usr1_count != 1
        || micros_application_sigaction(
            MICROS_SIGUSR1, 0, NULL, 0, MICROS_PM_SIGACTION_QUERY_ONLY, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || sa.disposition != MICROS_SIG_DFL
    ) {
        return false;
    }

    /* 3. Block SIGUSR2, raise it (remains pending), query pending, then unblock -> delivered! */
    usr2_count = 0;
    if (
        micros_application_sigaction(
            MICROS_SIGUSR2, MICROS_SIG_CATCH, handle_usr2, 0, 0, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || micros_application_sigprocmask(
            MICROS_SIG_BLOCK, MICROS_SIGNAL_BIT(MICROS_SIGUSR2), &sm
        ) != MICROS_APPLICATION_CLIENT_OK
        || sm.result != MICROS_PM_RESULT_OK
        || sm.old_mask != 0
        || micros_application_kill(0, MICROS_SIGUSR2, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || usr2_count != 0
        || micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm) != MICROS_APPLICATION_CLIENT_OK
        || sm.result != MICROS_PM_RESULT_OK
        || (sm.pending_mask & MICROS_SIGNAL_BIT(MICROS_SIGUSR2)) == 0
        || micros_application_sigprocmask(
            MICROS_SIG_UNBLOCK, MICROS_SIGNAL_BIT(MICROS_SIGUSR2), &sm
        ) != MICROS_APPLICATION_CLIENT_OK
        || sm.result != MICROS_PM_RESULT_OK
        || usr2_count != 1
    ) {
        return false;
    }

    /* 4. Nested signal: SIGUSR1 handler raises SIGUSR2 -> order must be 1 -> 2 -> 3! */
    usr1_count = 0;
    usr2_count = 0;
    nested_order = 0;
    trigger_nested_usr2 = true;
    if (
        micros_application_sigaction(
            MICROS_SIGUSR1, MICROS_SIG_CATCH, handle_usr1, 0, 0, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || micros_application_kill(0, MICROS_SIGUSR1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || usr1_count != 1
        || usr2_count != 1
        || nested_order != 123U
    ) {
        return false;
    }

    /* 5. SIGSUSPEND: block SIGUSR1, child sends SIGUSR1 to parent, sigsuspend(0) unblocks,
     * delivers handler, returns INTERRUPTED, and restores original mask (SIGUSR1 blocked)! */
    usr1_count = 0;
    if (
        micros_application_sigprocmask(
            MICROS_SIG_BLOCK, MICROS_SIGNAL_BIT(MICROS_SIGUSR1), &sm
        ) != MICROS_APPLICATION_CLIENT_OK
        || sm.result != MICROS_PM_RESULT_OK
        || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_kill(parent_pid, MICROS_SIGUSR1, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            return false;
        }
        micros_application_exit(0);
    }
    {
        uint64_t child_pid = pm.pid;

        if (
            micros_application_sigsuspend(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_INTERRUPTED
            || usr1_count != 1
            || micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm)
                != MICROS_APPLICATION_CLIENT_OK
            || sm.result != MICROS_PM_RESULT_OK
            || sm.old_mask != MICROS_SIGNAL_BIT(MICROS_SIGUSR1)
            || micros_application_sigprocmask(
                MICROS_SIG_SETMASK, 0, &sm
            ) != MICROS_APPLICATION_CLIENT_OK
            || sm.result != MICROS_PM_RESULT_OK
            || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            return false;
        }
    }
    return write_line("MICROS_SIGNALS_BASIC_PASS\n");
}

static bool check_ipc_eintr(void)
{
    struct micros_application_vfs_result vr;
    struct micros_application_pm_result pm;
    struct micros_application_sigprocmask_result sm;
    uint32_t r0;
    uint32_t w0;
    uint32_t r1;
    uint32_t w1;
    uint64_t child_pid;

    /* 1. Interrupt a child blocked in VFS pipe read with SIGUSR1 -> VFS returns INTERRUPTED. */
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

    usr1_count = 0;
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(r0, &vr);
        (void)micros_application_close(w1, &vr);
        if (
            micros_application_write(&client, w0, (const uint8_t *)"R", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
        ) {
            micros_application_exit(11);
        }
        if (
            micros_application_read(&client, r1, 4, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_INTERRUPTED
            || usr1_count != 1
        ) {
            micros_application_exit(12);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)micros_application_close(w0, &vr);
    (void)micros_application_close(r1, &vr);
    if (
        micros_application_read(&client, r0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.count != 1
    ) {
        return false;
    }
    /* Ensure child has entered read(r1) in VFS before signaling. */
    for (uint32_t i = 0; i < 4U; ++i) {
        (void)micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm);
    }
    if (
        micros_application_kill(child_pid, MICROS_SIGUSR1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        || micros_application_close(r0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_close(w1, &vr) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }

    /* 2. Interrupt a child blocked in PM wait() with SIGUSR1 -> PM wait returns INTERRUPTED! */
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    usr1_count = 0;
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t gc_pid;
        uint32_t gr;
        uint32_t gw;

        (void)micros_application_close(r0, &vr);
        if (
            micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
        ) {
            micros_application_exit(20);
        }
        gr = vr.descriptor;
        gw = vr.mode;
        if (
            micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(21);
        }
        if (pm.pid == 0) {
            (void)micros_application_close(w0, &vr);
            (void)micros_application_close(gw, &vr);
            /* Block quietly in VFS until SIGKILLed by child after wait EINTR. */
            (void)micros_application_read(&client, gr, 1, &vr);
            micros_application_exit(99);
        }
        gc_pid = pm.pid;
        (void)micros_application_close(gr, &vr);
        (void)micros_application_write(&client, w0, (const uint8_t *)"W", 1, &vr);
        if (
            micros_application_wait(gc_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_INTERRUPTED
            || usr1_count != 1
        ) {
            (void)micros_application_kill(gc_pid, MICROS_SIGKILL, &pm);
            (void)micros_application_wait(gc_pid, &pm);
            micros_application_exit(22);
        }
        if (
            micros_application_kill(gc_pid, MICROS_SIGKILL, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait(gc_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
            || pm.exit_code != MICROS_SIGKILL
        ) {
            micros_application_exit(23);
        }
        (void)micros_application_close(gw, &vr);
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)micros_application_close(w0, &vr);
    if (
        micros_application_read(&client, r0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        (void)micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm);
    }
    if (
        micros_application_kill(child_pid, MICROS_SIGUSR1, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        || micros_application_close(r0, &vr) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    return write_line("MICROS_SIGNALS_IPC_EINTR_PASS\n");
}

static bool check_job_control_chld_and_kill(void)
{
    struct micros_application_vfs_result vr;
    struct micros_application_pm_result pm;
    struct micros_application_sigaction_result sa;
    struct micros_application_sigprocmask_result sm;
    uint32_t r0;
    uint32_t w0;
    uint64_t child_pid;

    /* 1. PID 1 protection: SIGKILL and SIGSTOP do not harm init! */
    if (
        micros_application_kill(1, MICROS_SIGKILL, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_kill(1, MICROS_SIGSTOP, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }

    /* 2. SIGSTOP -> WUNTRACED -> SIGCONT -> WCONTINUED -> child resumes -> SIGKILL -> SIGNALED! */
    {
        uint32_t r1;
        uint32_t w1;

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
            (void)micros_application_close(r0, &vr);
            (void)micros_application_close(w1, &vr);
            (void)micros_application_write(&client, w0, (const uint8_t *)"S", 1, &vr);
            if (
                micros_application_read(&client, r1, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
                || vr.result != MICROS_VFS_RESULT_OK
                || client.page[0] != 'G'
            ) {
                micros_application_exit(61);
            }
            (void)micros_application_write(&client, w0, (const uint8_t *)"A", 1, &vr);
            (void)micros_application_read(&client, r1, 1, &vr);
            micros_application_exit(62);
        }
        child_pid = pm.pid;
        (void)micros_application_close(w0, &vr);
        (void)micros_application_close(r1, &vr);
        if (
            micros_application_read(&client, r0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_kill(child_pid, MICROS_SIGSTOP, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait_flags(child_pid, MICROS_PM_WAIT_UNTRACED, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.pid != child_pid
            || pm.exit_kind != MICROS_PM_EXIT_STOPPED
            || pm.exit_code != MICROS_SIGSTOP
            || micros_application_write(&client, w1, (const uint8_t *)"G", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_kill(child_pid, MICROS_SIGCONT, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait_flags(child_pid, MICROS_PM_WAIT_CONTINUED, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.pid != child_pid
            || pm.exit_kind != MICROS_PM_EXIT_CONTINUED
            || pm.exit_code != MICROS_SIGCONT
            || micros_application_read(&client, r0, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || client.page[0] != 'A'
        ) {
            return false;
        }
        for (uint32_t i = 0; i < 4U; ++i) {
            (void)micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm);
        }
        if (
            micros_application_kill(child_pid, MICROS_SIGKILL, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
            || pm.exit_code != MICROS_SIGKILL
            || micros_application_close(r0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_close(w1, &vr) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return false;
        }
    }

    /* 3. SIGCHLD delivery on child exit! */
    chld_count = 0;
    if (
        micros_application_sigaction(
            MICROS_SIGCHLD, MICROS_SIG_CATCH, handle_chld, 0, 0, &sa
        ) != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        || chld_count == 0
        || micros_application_sigaction(MICROS_SIGCHLD, MICROS_SIG_DFL, NULL, 0, 0, &sa)
            != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    return write_line("MICROS_SIGNALS_JOB_KILL_PASS\n");
}

static bool check_fork_exec_and_hardware_fault_signals(void)
{
    struct micros_application_pm_result pm;
    struct micros_application_sigaction_result sa;
    struct micros_application_sigprocmask_result sm;
    struct micros_application_vm_result vm_res;
    uint64_t child_pid;

    /* 1. Fork inherits SIGUSR1 handler & blocked SIGUSR2 mask while clearing pending signals;
     * exec resets caught handlers cleanly. */
    if (
        micros_application_sigprocmask(
            MICROS_SIG_BLOCK, MICROS_SIGNAL_BIT(MICROS_SIGUSR2), &sm
        ) != MICROS_APPLICATION_CLIENT_OK
        || sm.result != MICROS_PM_RESULT_OK
        || micros_application_kill(0, MICROS_SIGUSR2, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"echo", "sigexec-ok"};
        static const char *const envp[] = {"PATH=/bin"};

        if (
            micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &sm)
                != MICROS_APPLICATION_CLIENT_OK
            || sm.result != MICROS_PM_RESULT_OK
            || sm.old_mask != MICROS_SIGNAL_BIT(MICROS_SIGUSR2)
            || sm.pending_mask != 0
            || micros_application_sigaction(
                MICROS_SIGUSR1, 0, NULL, 0, MICROS_PM_SIGACTION_QUERY_ONLY, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
            || sa.disposition != MICROS_SIG_CATCH
        ) {
            micros_application_exit(31);
        }
        (void)micros_application_exec(&client, "/bin/echo", argv, 2, envp, 1, &pm);
        micros_application_exit(32);
    }
    child_pid = pm.pid;
    /* Discard parent's pending SIGUSR2 and unblock. */
    if (
        micros_application_sigaction(MICROS_SIGUSR2, MICROS_SIG_IGN, NULL, 0, 0, &sa)
            != MICROS_APPLICATION_CLIENT_OK
        || micros_application_sigprocmask(MICROS_SIG_SETMASK, 0, &sm)
            != MICROS_APPLICATION_CLIENT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 2. Catch hardware ILLEGAL_INSTRUCTION as SIGILL, advance sepc += 2, resume cleanly! */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        caught_sigill = 0;
        if (
            micros_application_sigaction(
                MICROS_SIGILL, MICROS_SIG_CATCH, handle_sigill, 0, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(41);
        }
#if defined(__riscv)
        __asm__ volatile(".option push\n.option rvc\nc.unimp\n.option pop\n" ::: "memory");
#endif
        micros_application_exit(caught_sigill == 1 ? 0 : 42);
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

    /* 3. Catch hardware STORE_PAGE_FAULT as SIGSEGV, mprotect(RW), retry store & verify! */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        volatile uint64_t *slot;

        caught_sigsegv = 0;
        if (
            micros_application_mmap(
                0, 4096, MICROS_VM_PROT_READ,
                MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm_res
            ) != MICROS_APPLICATION_CLIENT_OK
            || vm_res.result != MICROS_VM_USER_RESULT_OK
        ) {
            micros_application_exit(51);
        }
        segv_page_va = vm_res.address;
        if (
            micros_application_sigaction(
                MICROS_SIGSEGV, MICROS_SIG_CATCH, handle_sigsegv, 0, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(52);
        }
        slot = (volatile uint64_t *)(uintptr_t)segv_page_va;
        *slot = UINT64_C(0x5165e67123456789);
        if (caught_sigsegv != 1 || *slot != UINT64_C(0x5165e67123456789)) {
            micros_application_exit(53);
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

    /* 4. Finding 3 regression: unwritable signal stack + caught SIGSEGV with SA_NODEFER must
     * terminate cleanly with EXIT_SIGNALED + SIGSEGV (no infinite livelock!). */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_sigaction(
                MICROS_SIGSEGV, MICROS_SIG_CATCH, handle_sigsegv, 0, MICROS_SA_NODEFER, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(61);
        }
#if defined(__riscv)
        __asm__ volatile(
            "li sp, 0x1000\n"
            "ld zero, 0(zero)\n"
            ::: "memory"
        );
#endif
        micros_application_exit(62);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
        || pm.exit_code != MICROS_SIGSEGV
    ) {
        return false;
    }

    /* 5. Forged/unmapped sigreturn frame terminates caller with EXIT_SIGNALED + SIGSEGV. */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        micros_application_sigreturn(UINT64_C(0x1000));
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
        || pm.exit_code != MICROS_SIGSEGV
    ) {
        return false;
    }

    /* 6. Findings 7 & 9 regression: self-stop via kill(0, SIGSTOP), SIGTERM deferred while
     * stopped until SIGCONT, and kill(zombie_pid, 0) returning OK before wait() reaps it. */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_kill(0, MICROS_SIGSTOP, &pm);
        micros_application_exit(71);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait_flags(child_pid, MICROS_PM_WAIT_UNTRACED, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_STOPPED
        || pm.exit_code != MICROS_SIGSTOP
        || micros_application_kill(child_pid, MICROS_SIGTERM, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait_flags(child_pid, MICROS_PM_WAIT_NOHANG, &pm)
            != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.pid != 0
        || micros_application_kill(child_pid, MICROS_SIGCONT, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
        || pm.exit_code != MICROS_SIGTERM
    ) {
        return false;
    }
    {
        struct micros_application_vfs_result vr;
        uint32_t zr;
        uint32_t zw;

        if (
            micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        zr = vr.descriptor;
        zw = vr.mode;
        if (
            micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            return false;
        }
        if (pm.pid == 0) {
            (void)micros_application_close(zr, &vr);
            micros_application_exit(0);
        }
        child_pid = pm.pid;
        (void)micros_application_close(zw, &vr);
        /* Pipe EOF confirms child exited and is now exiting/zombie before wait() reaps it. */
        if (
            micros_application_read(&client, zr, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || vr.count != 0
            || micros_application_close(zr, &vr) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_kill(child_pid, 0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            return false;
        }
    }
    return write_line("MICROS_SIGNALS_FORK_EXEC_FAULT_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)argc;
    (void)argv;
    (void)envp;

    if (
        !check_basic_masks_nested_and_suspend()
        || !check_ipc_eintr()
        || !check_job_control_chld_and_kill()
        || !check_fork_exec_and_hardware_fault_signals()
    ) {
        (void)write_line("MICROS_SIGNALS_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}
