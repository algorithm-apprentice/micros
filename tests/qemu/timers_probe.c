#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/signal.h"

static struct micros_application_client client;
static volatile uint32_t alarm_hits;
static volatile uint32_t order_count;
static volatile uint32_t order_log[16];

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

static uint64_t ts_to_ns(const struct micros_application_time_result *tr)
{
    return tr->sec * MICROS_CLOCK_NS_PER_SEC + tr->nsec;
}

static void on_alarm(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)frame;
    if (signo == MICROS_SIGALRM) {
        alarm_hits = alarm_hits + 1U;
    }
}

static void on_order_signal(uint32_t signo, struct micros_signal_frame *frame)
{
    uint32_t idx = order_count;

    (void)frame;
    if (idx < 16U) {
        order_log[idx] = signo;
    }
    order_count = idx + 1U;
}

static bool check_clocks_and_cpu(void)
{
    struct micros_application_time_result tr;
    struct micros_application_pm_result pm;
    uint64_t mono0;
    uint64_t mono1;
    uint64_t real_after;
    uint64_t cpu0;
    uint64_t cpu1;
    volatile uint64_t acc = 0;

    if (
        micros_application_clock_getres(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || tr.sec != 0 || tr.nsec != MICROS_CLOCK_RESOLUTION_NS
        || micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    mono0 = ts_to_ns(&tr);
    if (
        micros_application_clock_gettime(MICROS_CLOCK_PROCESS_CPUTIME_ID, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    cpu0 = ts_to_ns(&tr);
    /* Run deterministic CPU work so PROCESS_CPUTIME_ID advances strictly! */
    for (uint64_t i = 0; i < 400000U; ++i) {
        acc += i ^ (acc >> 1);
    }
    (void)acc;
    if (
        micros_application_clock_gettime(MICROS_CLOCK_PROCESS_CPUTIME_ID, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    cpu1 = ts_to_ns(&tr);
    if (
        cpu1 <= cpu0
        || micros_application_clock_gettime(MICROS_CLOCK_THREAD_CPUTIME_ID, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || ts_to_ns(&tr) < cpu1
    ) {
        return false;
    }

    /* Root sets CLOCK_REALTIME to 200.0s -> REALTIME advances while MONOTONIC does not jump. */
    if (
        micros_application_clock_settime(MICROS_CLOCK_REALTIME, 200, 0, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_clock_gettime(MICROS_CLOCK_REALTIME, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    real_after = ts_to_ns(&tr);
    if (
        micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    mono1 = ts_to_ns(&tr);
    if (
        real_after < UINT64_C(200) * MICROS_CLOCK_NS_PER_SEC
        || mono1 < mono0
        || mono1 >= UINT64_C(100) * MICROS_CLOCK_NS_PER_SEC
    ) {
        return false;
    }

    /* Non-root fork child must get MICROS_PM_RESULT_ACCESS from clock_settime(CLOCK_REALTIME). */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_setuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_clock_settime(MICROS_CLOCK_REALTIME, 300, 0, &tr)
                != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_ACCESS
        ) {
            micros_application_exit(11);
        }
        micros_application_exit(0);
    }
    if (
        micros_application_wait(pm.pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }
    return write_line("MICROS_TIMER_CLOCKS_PASS\n");
}

static bool check_sleeps_and_eintr(void)
{
    struct micros_application_time_result tr;
    struct micros_application_sigaction_result sa;
    uint64_t t0;
    uint64_t t1;
    uint64_t target;

    /* 1. Relative nanosleep(30ms) sleeps at least 30ms monotonic. */
    if (
        micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    t0 = ts_to_ns(&tr);
    if (
        micros_application_nanosleep(0, UINT64_C(30000000), &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    t1 = ts_to_ns(&tr);
    if (t1 < t0 + UINT64_C(30000000)) {
        return false;
    }

    /* 2. Absolute clock_nanosleep(MONOTONIC, TIMER_ABSTIME, now + 30ms). */
    target = t1 + UINT64_C(30000000);
    if (
        micros_application_clock_nanosleep(
            MICROS_CLOCK_MONOTONIC, MICROS_TIMER_ABSTIME,
            target / MICROS_CLOCK_NS_PER_SEC, target % MICROS_CLOCK_NS_PER_SEC, &tr
        ) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || ts_to_ns(&tr) < target
    ) {
        return false;
    }

    /* 3. Signal interruption (EINTR): catch SIGALRM, arm ITIMER_REAL=30ms, call nanosleep(2s) ->
     * returns INTERRUPTED with > 1.0s remaining and handler ran! */
    alarm_hits = 0;
    if (
        micros_application_sigaction(MICROS_SIGALRM, MICROS_SIG_CATCH, on_alarm, 0, 0, &sa)
            != MICROS_APPLICATION_CLIENT_OK
        || sa.result != MICROS_PM_RESULT_OK
        || micros_application_setitimer(MICROS_ITIMER_REAL, UINT64_C(30000000), 0, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_nanosleep(2, 0, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_INTERRUPTED
        || alarm_hits != 1U
        || ts_to_ns(&tr) < MICROS_CLOCK_NS_PER_SEC
        || ts_to_ns(&tr) >= UINT64_C(2) * MICROS_CLOCK_NS_PER_SEC
    ) {
        return false;
    }
    return write_line("MICROS_TIMER_SLEEP_EINTR_PASS\n");
}

static bool check_itimer_posix_exec_and_ordering(void)
{
    struct micros_application_time_result tr;
    struct micros_application_sigaction_result sa;
    struct micros_application_pm_result pm;
    uint32_t tid1;
    uint32_t tid2;

    /* 1. Periodic setitimer(ITIMER_REAL, 20ms, 20ms): catch >= 3 hits then disarm. */
    alarm_hits = 0;
    if (
        micros_application_setitimer(
            MICROS_ITIMER_REAL, UINT64_C(20000000), UINT64_C(20000000), &tr
        ) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    while (alarm_hits < 3U) {
        (void)micros_application_nanosleep(0, UINT64_C(100000000), &tr);
    }
    if (
        micros_application_setitimer(MICROS_ITIMER_REAL, 0, 0, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || tr.nsec != UINT64_C(20000000)
    ) {
        return false;
    }

    /* 2. Fork/exec inheritance: child arms alarm(5) AND POSIX timer tid1; grandchild confirms
     * neither is inherited on fork; child execs /sbin/timertest exec_check confirming alarm
     * IS preserved across exec while POSIX timer IS deleted! */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"timertest", "exec_check"};
        static const char *const envp[] = {"PATH=/bin:/sbin"};
        uint32_t child_tid;

        if (
            micros_application_timer_create(MICROS_CLOCK_MONOTONIC, MICROS_SIGUSR1, &tr)
                != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(21);
        }
        child_tid = tr.value_u32;
        if (
            micros_application_timer_settime(child_tid, 0, UINT64_C(5) * MICROS_CLOCK_NS_PER_SEC, 0, &tr)
                != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
            || micros_application_alarm(5, &tr) != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
            || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(22);
        }
        if (pm.pid == 0) {
            /* Grandchild: neither ITIMER_REAL nor POSIX timer is inherited across fork! */
            if (
                micros_application_getitimer(MICROS_ITIMER_REAL, &tr)
                    != MICROS_APPLICATION_CLIENT_OK
                || tr.result != MICROS_PM_RESULT_OK
                || tr.sec != 0 || tr.nsec != 0
                || micros_application_timer_gettime(child_tid, &tr)
                    != MICROS_APPLICATION_CLIENT_OK
                || tr.result != MICROS_PM_RESULT_NOT_FOUND
            ) {
                micros_application_exit(23);
            }
            micros_application_exit(0);
        }
        if (
            micros_application_wait(pm.pid, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || pm.exit_kind != MICROS_PM_EXIT_NORMAL
            || pm.exit_code != 0
        ) {
            micros_application_exit(24);
        }
        (void)micros_application_exec(&client, "/sbin/timertest", argv, 2, envp, 1, &pm);
        micros_application_exit(25);
    }
    if (
        micros_application_wait(pm.pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 3. POSIX timer_create / timer_settime / expiration ordering / timer_gettime / timer_delete:
     * Arm tid1 (SIGUSR2, 70ms) first, then tid2 (SIGUSR1, 20ms) -> SIGUSR1 fires strictly before SIGUSR2! */
    order_count = 0;
    {
        uint64_t order_mask =
            MICROS_SIGNAL_BIT(MICROS_SIGUSR1) | MICROS_SIGNAL_BIT(MICROS_SIGUSR2);

        if (
            micros_application_sigaction(
                MICROS_SIGUSR1, MICROS_SIG_CATCH, on_order_signal, order_mask, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
            || micros_application_sigaction(
                MICROS_SIGUSR2, MICROS_SIG_CATCH, on_order_signal, order_mask, 0, &sa
            ) != MICROS_APPLICATION_CLIENT_OK
            || sa.result != MICROS_PM_RESULT_OK
            || micros_application_timer_create(MICROS_CLOCK_MONOTONIC, MICROS_SIGUSR2, &tr)
                != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
        ) {
            return false;
        }
    }
    tid1 = tr.value_u32;
    if (
        micros_application_timer_create(MICROS_CLOCK_MONOTONIC, MICROS_SIGUSR1, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    tid2 = tr.value_u32;
    if (
        micros_application_timer_settime(tid1, 0, UINT64_C(70000000), 0, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_timer_settime(tid2, 0, UINT64_C(20000000), 0, &tr)
            != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_timer_gettime(tid1, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || tr.sec == 0
    ) {
        return false;
    }
    while (order_count < 2U) {
        (void)micros_application_nanosleep(0, UINT64_C(200000000), &tr);
    }
    if (
        order_log[0] != MICROS_SIGUSR1
        || order_log[1] != MICROS_SIGUSR2
        || micros_application_timer_getoverrun(tid1, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_timer_delete(tid1, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
        || micros_application_timer_delete(tid2, &tr) != MICROS_APPLICATION_CLIENT_OK
        || tr.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    return write_line("MICROS_TIMER_POSIX_ORDER_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    if (argc == 2 && str_eq(argv[1], "exec_check")) {
        struct micros_application_time_result tr;

        /* Verify alarm(5) survived exec AND POSIX timer (id 1) was deleted by exec! */
        if (
            micros_application_getitimer(MICROS_ITIMER_REAL, &tr) != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
            || tr.sec == 0
            || micros_application_timer_gettime(1, &tr) != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_NOT_FOUND
            || micros_application_alarm(0, &tr) != MICROS_APPLICATION_CLIENT_OK
            || tr.result != MICROS_PM_RESULT_OK
            || tr.value_u32 == 0
        ) {
            return 31;
        }
        return 0;
    }
    if (
        !check_clocks_and_cpu()
        || !check_sleeps_and_eintr()
        || !check_itimer_posix_exec_and_ordering()
    ) {
        (void)write_line("MICROS_TIMER_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}
