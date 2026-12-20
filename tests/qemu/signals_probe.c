#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/signal.h"

static struct app_client client;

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
    enum vfs_result ignored;

    while (text[len] != '\0') {
        ++len;
    }
    return app_write_all(&client, 1, (const uint8_t *)text, len, &ignored)
        == APP_CLIENT_OK
        && ignored == VFS_RESULT_OK;
}

static void handle_usr1(uint32_t signo, struct signal_frame *frame)
{
    (void)frame;
    if (signo != KSIGUSR1) {
        return;
    }
    ++usr1_count;
    if (trigger_nested_usr2) {
        struct app_pm_result pm_res;

        trigger_nested_usr2 = false;
        nested_order = nested_order * 10U + 1U;
        if (
            app_kill(0, KSIGUSR2, &pm_res) == APP_CLIENT_OK
            && pm_res.result == PM_RESULT_OK
        ) {
            nested_order = nested_order * 10U + 3U;
        }
    }
}

static void handle_usr2(uint32_t signo, struct signal_frame *frame)
{
    (void)frame;
    if (signo != KSIGUSR2) {
        return;
    }
    ++usr2_count;
    nested_order = nested_order * 10U + 2U;
}

static void handle_chld(uint32_t signo, struct signal_frame *frame)
{
    (void)frame;
    if (signo == KSIGCHLD) {
        ++chld_count;
    }
}

static void handle_sigill(uint32_t signo, struct signal_frame *frame)
{
    if (signo == KSIGILL && frame != NULL) {
        caught_sigill = 1;
        /* Skip the 2-byte compressed c.unimp instruction. */
        frame->saved_context.sepc += 2;
    }
}

static void handle_sigsegv(uint32_t signo, struct signal_frame *frame)
{
    struct app_vm_result vm_res;

    if (signo == KSIGSEGV && frame != NULL && segv_page_va != 0) {
        if (
            app_mprotect(
                segv_page_va, 4096, VM_PROT_READ | VM_PROT_WRITE, &vm_res
            ) == APP_CLIENT_OK
            && vm_res.result == VM_USER_RESULT_OK
        ) {
            caught_sigsegv = 1;
        }
    }
}

static bool check_basic_masks_nested_and_suspend(void)
{
    struct app_sigaction_result sa;
    struct app_sigprocmask_result sm;
    struct app_pm_result pm;
    uint64_t parent_pid = micros_application_pid;

    /* 1. Reject catching SIGKILL / SIGSTOP. */
    if (
        app_sigaction(
            KSIGKILL, KSIG_CATCH, handle_usr1, 0, 0, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_MALFORMED
        || app_sigaction(
            KSIGSTOP, KSIG_IGN, NULL, 0, 0, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_MALFORMED
    ) {
        return false;
    }

    /* 2. Install SIGUSR1 with SA_RESETHAND, raise self, verify handler ran and reset to SIG_DFL. */
    usr1_count = 0;
    if (
        app_sigaction(
            KSIGUSR1, KSIG_CATCH, handle_usr1, 0, KSA_RESETHAND, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || sa.disposition != KSIG_DFL
        || app_kill(0, KSIGUSR1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || usr1_count != 1
        || app_sigaction(
            KSIGUSR1, 0, NULL, 0, PM_SIGACTION_QUERY_ONLY, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || sa.disposition != KSIG_DFL
    ) {
        return false;
    }

    /* 3. Block SIGUSR2, raise it (remains pending), query pending, then unblock -> delivered! */
    usr2_count = 0;
    if (
        app_sigaction(
            KSIGUSR2, KSIG_CATCH, handle_usr2, 0, 0, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || app_sigprocmask(
            KSIG_BLOCK, SIGNAL_BIT(KSIGUSR2), &sm
        ) != APP_CLIENT_OK
        || sm.result != PM_RESULT_OK
        || sm.old_mask != 0
        || app_kill(0, KSIGUSR2, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || usr2_count != 0
        || app_sigprocmask(KSIG_QUERY, 0, &sm) != APP_CLIENT_OK
        || sm.result != PM_RESULT_OK
        || (sm.pending_mask & SIGNAL_BIT(KSIGUSR2)) == 0
        || app_sigprocmask(
            KSIG_UNBLOCK, SIGNAL_BIT(KSIGUSR2), &sm
        ) != APP_CLIENT_OK
        || sm.result != PM_RESULT_OK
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
        app_sigaction(
            KSIGUSR1, KSIG_CATCH, handle_usr1, 0, 0, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || app_kill(0, KSIGUSR1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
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
        app_sigprocmask(
            KSIG_BLOCK, SIGNAL_BIT(KSIGUSR1), &sm
        ) != APP_CLIENT_OK
        || sm.result != PM_RESULT_OK
        || app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            app_kill(parent_pid, KSIGUSR1, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
        ) {
            return false;
        }
        micros_application_exit(0);
    }
    {
        uint64_t child_pid = pm.pid;

        if (
            app_sigsuspend(0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_INTERRUPTED
            || usr1_count != 1
            || app_sigprocmask(KSIG_QUERY, 0, &sm)
                != APP_CLIENT_OK
            || sm.result != PM_RESULT_OK
            || sm.old_mask != SIGNAL_BIT(KSIGUSR1)
            || app_sigprocmask(
                KSIG_SETMASK, 0, &sm
            ) != APP_CLIENT_OK
            || sm.result != PM_RESULT_OK
            || app_wait(child_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.exit_kind != PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            return false;
        }
    }
    return write_line("MICROS_SIGNALS_BASIC_PASS\n");
}

static bool check_ipc_eintr(void)
{
    struct app_vfs_result vr;
    struct app_pm_result pm;
    struct app_sigprocmask_result sm;
    uint32_t r0;
    uint32_t w0;
    uint32_t r1;
    uint32_t w1;
    uint64_t child_pid;

    /* 1. Interrupt a child blocked in VFS pipe read with SIGUSR1 -> VFS returns INTERRUPTED. */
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

    usr1_count = 0;
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_close(r0, &vr);
        (void)app_close(w1, &vr);
        if (
            app_write(&client, w0, (const uint8_t *)"R", 1, &vr)
                != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
        ) {
            micros_application_exit(11);
        }
        if (
            app_read(&client, r1, 4, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_INTERRUPTED
            || usr1_count != 1
        ) {
            micros_application_exit(12);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)app_close(w0, &vr);
    (void)app_close(r1, &vr);
    if (
        app_read(&client, r0, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
        || vr.count != 1
    ) {
        return false;
    }
    /* Ensure child has entered read(r1) in VFS before signaling. */
    for (uint32_t i = 0; i < 4U; ++i) {
        (void)app_sigprocmask(KSIG_QUERY, 0, &sm);
    }
    if (
        app_kill(child_pid, KSIGUSR1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
        || app_close(r0, &vr) != APP_CLIENT_OK
        || app_close(w1, &vr) != APP_CLIENT_OK
    ) {
        return false;
    }

    /* 2. Interrupt a child blocked in PM wait() with SIGUSR1 -> PM wait returns INTERRUPTED! */
    if (
        app_pipe(0, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    r0 = vr.descriptor;
    w0 = vr.mode;
    usr1_count = 0;
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        uint64_t gc_pid;
        uint32_t gr;
        uint32_t gw;

        (void)app_close(r0, &vr);
        if (
            app_pipe(0, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
        ) {
            micros_application_exit(20);
        }
        gr = vr.descriptor;
        gw = vr.mode;
        if (
            app_fork(&pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
        ) {
            micros_application_exit(21);
        }
        if (pm.pid == 0) {
            (void)app_close(w0, &vr);
            (void)app_close(gw, &vr);
            /* Block quietly in VFS until SIGKILLed by child after wait EINTR. */
            (void)app_read(&client, gr, 1, &vr);
            micros_application_exit(99);
        }
        gc_pid = pm.pid;
        (void)app_close(gr, &vr);
        (void)app_write(&client, w0, (const uint8_t *)"W", 1, &vr);
        if (
            app_wait(gc_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_INTERRUPTED
            || usr1_count != 1
        ) {
            (void)app_kill(gc_pid, KSIGKILL, &pm);
            (void)app_wait(gc_pid, &pm);
            micros_application_exit(22);
        }
        if (
            app_kill(gc_pid, KSIGKILL, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait(gc_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.exit_kind != PM_EXIT_SIGNALED
            || pm.exit_code != KSIGKILL
        ) {
            micros_application_exit(23);
        }
        (void)app_close(gw, &vr);
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    (void)app_close(w0, &vr);
    if (
        app_read(&client, r0, 1, &vr) != APP_CLIENT_OK
        || vr.result != VFS_RESULT_OK
    ) {
        return false;
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        (void)app_sigprocmask(KSIG_QUERY, 0, &sm);
    }
    if (
        app_kill(child_pid, KSIGUSR1, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
        || app_close(r0, &vr) != APP_CLIENT_OK
    ) {
        return false;
    }
    return write_line("MICROS_SIGNALS_IPC_EINTR_PASS\n");
}

static bool check_job_control_chld_and_kill(void)
{
    struct app_vfs_result vr;
    struct app_pm_result pm;
    struct app_sigaction_result sa;
    struct app_sigprocmask_result sm;
    uint32_t r0;
    uint32_t w0;
    uint64_t child_pid;

    /* 1. PID 1 protection: SIGKILL and SIGSTOP do not harm init! */
    if (
        app_kill(1, KSIGKILL, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_kill(1, KSIGSTOP, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }

    /* 2. SIGSTOP -> WUNTRACED -> SIGCONT -> WCONTINUED -> child resumes -> SIGKILL -> SIGNALED! */
    {
        uint32_t r1;
        uint32_t w1;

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
            (void)app_close(r0, &vr);
            (void)app_close(w1, &vr);
            (void)app_write(&client, w0, (const uint8_t *)"S", 1, &vr);
            if (
                app_read(&client, r1, 1, &vr) != APP_CLIENT_OK
                || vr.result != VFS_RESULT_OK
                || client.page[0] != 'G'
            ) {
                micros_application_exit(61);
            }
            (void)app_write(&client, w0, (const uint8_t *)"A", 1, &vr);
            (void)app_read(&client, r1, 1, &vr);
            micros_application_exit(62);
        }
        child_pid = pm.pid;
        (void)app_close(w0, &vr);
        (void)app_close(r1, &vr);
        if (
            app_read(&client, r0, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || app_kill(child_pid, KSIGSTOP, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait_flags(child_pid, PM_WAIT_UNTRACED, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.pid != child_pid
            || pm.exit_kind != PM_EXIT_STOPPED
            || pm.exit_code != KSIGSTOP
            || app_write(&client, w1, (const uint8_t *)"G", 1, &vr)
                != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || app_kill(child_pid, KSIGCONT, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait_flags(child_pid, PM_WAIT_CONTINUED, &pm)
                != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.pid != child_pid
            || pm.exit_kind != PM_EXIT_CONTINUED
            || pm.exit_code != KSIGCONT
            || app_read(&client, r0, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || client.page[0] != 'A'
        ) {
            return false;
        }
        for (uint32_t i = 0; i < 4U; ++i) {
            (void)app_sigprocmask(KSIG_QUERY, 0, &sm);
        }
        if (
            app_kill(child_pid, KSIGKILL, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait(child_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.exit_kind != PM_EXIT_SIGNALED
            || pm.exit_code != KSIGKILL
            || app_close(r0, &vr) != APP_CLIENT_OK
            || app_close(w1, &vr) != APP_CLIENT_OK
        ) {
            return false;
        }
    }

    /* 3. SIGCHLD delivery on child exit! */
    chld_count = 0;
    if (
        app_sigaction(
            KSIGCHLD, KSIG_CATCH, handle_chld, 0, 0, &sa
        ) != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
        || app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
        || chld_count == 0
        || app_sigaction(KSIGCHLD, KSIG_DFL, NULL, 0, 0, &sa)
            != APP_CLIENT_OK
        || sa.result != PM_RESULT_OK
    ) {
        return false;
    }
    return write_line("MICROS_SIGNALS_JOB_KILL_PASS\n");
}

static bool check_fork_exec_and_hardware_fault_signals(void)
{
    struct app_pm_result pm;
    struct app_sigaction_result sa;
    struct app_sigprocmask_result sm;
    struct app_vm_result vm_res;
    uint64_t child_pid;

    /* 1. Fork inherits SIGUSR1 handler & blocked SIGUSR2 mask while clearing pending signals;
     * exec resets caught handlers cleanly. */
    if (
        app_sigprocmask(
            KSIG_BLOCK, SIGNAL_BIT(KSIGUSR2), &sm
        ) != APP_CLIENT_OK
        || sm.result != PM_RESULT_OK
        || app_kill(0, KSIGUSR2, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"echo", "sigexec-ok"};
        static const char *const envp[] = {"PATH=/bin"};

        if (
            app_sigprocmask(KSIG_QUERY, 0, &sm)
                != APP_CLIENT_OK
            || sm.result != PM_RESULT_OK
            || sm.old_mask != SIGNAL_BIT(KSIGUSR2)
            || sm.pending_mask != 0
            || app_sigaction(
                KSIGUSR1, 0, NULL, 0, PM_SIGACTION_QUERY_ONLY, &sa
            ) != APP_CLIENT_OK
            || sa.result != PM_RESULT_OK
            || sa.disposition != KSIG_CATCH
        ) {
            micros_application_exit(31);
        }
        (void)app_exec(&client, "/bin/echo", argv, 2, envp, 1, &pm);
        micros_application_exit(32);
    }
    child_pid = pm.pid;
    /* Discard parent's pending SIGUSR2 and unblock. */
    if (
        app_sigaction(KSIGUSR2, KSIG_IGN, NULL, 0, 0, &sa)
            != APP_CLIENT_OK
        || app_sigprocmask(KSIG_SETMASK, 0, &sm)
            != APP_CLIENT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 2. Catch hardware ILLEGAL_INSTRUCTION as SIGILL, advance sepc += 2, resume cleanly! */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        caught_sigill = 0;
        if (
            app_sigaction(
                KSIGILL, KSIG_CATCH, handle_sigill, 0, 0, &sa
            ) != APP_CLIENT_OK
            || sa.result != PM_RESULT_OK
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
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 3. Catch hardware STORE_PAGE_FAULT as SIGSEGV, mprotect(RW), retry store & verify! */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        volatile uint64_t *slot;

        caught_sigsegv = 0;
        if (
            app_mmap(
                0, 4096, VM_PROT_READ,
                VM_MAP_PRIVATE | VM_MAP_ANONYMOUS, &vm_res
            ) != APP_CLIENT_OK
            || vm_res.result != VM_USER_RESULT_OK
        ) {
            micros_application_exit(51);
        }
        segv_page_va = vm_res.address;
        if (
            app_sigaction(
                KSIGSEGV, KSIG_CATCH, handle_sigsegv, 0, 0, &sa
            ) != APP_CLIENT_OK
            || sa.result != PM_RESULT_OK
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
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 4. Finding 3 regression: unwritable signal stack + caught SIGSEGV with SA_NODEFER must
     * terminate cleanly with EXIT_SIGNALED + SIGSEGV (no infinite livelock!). */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            app_sigaction(
                KSIGSEGV, KSIG_CATCH, handle_sigsegv, 0, KSA_NODEFER, &sa
            ) != APP_CLIENT_OK
            || sa.result != PM_RESULT_OK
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
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_SIGNALED
        || pm.exit_code != KSIGSEGV
    ) {
        return false;
    }

    /* 5. Forged/unmapped sigreturn frame terminates caller with EXIT_SIGNALED + SIGSEGV. */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        app_sigreturn(UINT64_C(0x1000));
    }
    child_pid = pm.pid;
    if (
        app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_SIGNALED
        || pm.exit_code != KSIGSEGV
    ) {
        return false;
    }

    /* 6. Findings 7 & 9 regression: self-stop via kill(0, SIGSTOP), SIGTERM deferred while
     * stopped until SIGCONT, and kill(zombie_pid, 0) returning OK before wait() reaps it. */
    if (
        app_fork(&pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)app_kill(0, KSIGSTOP, &pm);
        micros_application_exit(71);
    }
    child_pid = pm.pid;
    if (
        app_wait_flags(child_pid, PM_WAIT_UNTRACED, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_STOPPED
        || pm.exit_code != KSIGSTOP
        || app_kill(child_pid, KSIGTERM, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait_flags(child_pid, PM_WAIT_NOHANG, &pm)
            != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.pid != 0
        || app_kill(child_pid, KSIGCONT, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || app_wait(child_pid, &pm) != APP_CLIENT_OK
        || pm.result != PM_RESULT_OK
        || pm.exit_kind != PM_EXIT_SIGNALED
        || pm.exit_code != KSIGTERM
    ) {
        return false;
    }
    {
        struct app_vfs_result vr;
        uint32_t zr;
        uint32_t zw;

        if (
            app_pipe(0, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
        ) {
            return false;
        }
        zr = vr.descriptor;
        zw = vr.mode;
        if (
            app_fork(&pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
        ) {
            return false;
        }
        if (pm.pid == 0) {
            (void)app_close(zr, &vr);
            micros_application_exit(0);
        }
        child_pid = pm.pid;
        (void)app_close(zw, &vr);
        /* Pipe EOF confirms child exited and is now exiting/zombie before wait() reaps it. */
        if (
            app_read(&client, zr, 1, &vr) != APP_CLIENT_OK
            || vr.result != VFS_RESULT_OK
            || vr.count != 0
            || app_close(zr, &vr) != APP_CLIENT_OK
            || app_kill(child_pid, 0, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || app_wait(child_pid, &pm) != APP_CLIENT_OK
            || pm.result != PM_RESULT_OK
            || pm.exit_kind != PM_EXIT_NORMAL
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
