#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void fail_step(int step)
{
    printf("MICROS_SYSINFO_PROBE_FAIL step=%d errno=%d\n", step, errno);
    _exit(step);
}

static int run_ps_capture(char *const argv[], char *out, size_t cap)
{
    int pfd[2];
    pid_t pid;
    size_t used = 0;
    int st = 0;

    if (pipe(pfd) != 0) {
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], 1) < 0) {
            _exit(120);
        }
        close(pfd[1]);
        execv("/bin/ps", argv);
        _exit(121);
    }
    close(pfd[1]);
    while (used + 1U < cap) {
        ssize_t n = read(pfd[0], out + used, cap - 1U - used);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
    }
    out[used] = '\0';
    close(pfd[0]);
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("PS_FAIL st=0x%x used=%zu out=[%s]\n", st, used, out);
        return -1;
    }
    return (int)used;
}

static uint64_t double_to_bits(double value)
{
    uint64_t bits = 0;

    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static struct micros_load_info base;
static struct micros_load_info busy;
static struct micros_load_info post_kill;
static struct micros_load_info after;
static char ps_buf[2048];

int main(void)
{
    struct sysinfo si;
    double avgs[3];
    int p1[2];
    int p2[2];
    pid_t c1;
    pid_t c2;
    char ch = 0;
    int st = 0;
    uint32_t peak_runnable = 0;
    uint16_t max_hist = 0;

    /* 1. Negative argument checks for getloadinfo, sysinfo, getloadavg */
    errno = 0;
    if (getloadinfo(NULL) != -1 || errno != EFAULT) {
        fail_step(1);
    }
    errno = 0;
    if (sysinfo(NULL) != -1 || errno != EFAULT) {
        fail_step(2);
    }
    errno = 0;
    if (getloadavg(NULL, 1) != -1 || errno != EINVAL) {
        fail_step(3);
    }
    errno = 0;
    if (getloadavg(avgs, -1) != -1 || errno != EINVAL) {
        fail_step(4);
    }
    if (getloadavg(avgs, 0) != 0) {
        fail_step(5);
    }

    /* 2. Baseline live load & sysinfo snapshot */
    if (getloadinfo(&base) != 0) {
        fail_step(6);
    }
    if (
        base.version != MICROS_LOAD_INFO_VERSION
        || base.size != MICROS_LOAD_INFO_SIZE
        || base.fixed_scale != MICROS_LOAD_FIXED_SCALE
        || base.history_capacity != MICROS_LOAD_HISTORY_SLOTS
        || base.live_processes < 7U
        || base.live_threads < 7U
        || base.current_runnable < 1U
        || base.total_frames == 0U
        || base.free_frames == 0U
        || base.free_frames > base.total_frames
    ) {
        fail_step(7);
    }
    if (
        sysinfo(&si) != 0
        || si.procs < 7U
        || si.mem_unit != 4096U
        || si.totalram != (unsigned long)base.total_frames
        || si.freeram == 0U
        || si.freeram > si.totalram
    ) {
        fail_step(8);
    }

    /* 3. Deterministic CPU-load scenario: spawn 2 active CPU-spinning children */
    if (pipe(p1) != 0 || pipe(p2) != 0) {
        fail_step(9);
    }
    c1 = fork();
    if (c1 < 0) {
        fail_step(10);
    }
    if (c1 == 0) {
        volatile uint64_t spin = 0;
        char r = '1';

        close(p1[0]);
        close(p2[0]);
        close(p2[1]);
        if (write(p1[1], &r, 1) != 1) {
            _exit(201);
        }
        close(p1[1]);
        for (;;) {
            ++spin;
        }
    }
    close(p1[1]);

    c2 = fork();
    if (c2 < 0) {
        fail_step(11);
    }
    if (c2 == 0) {
        volatile uint64_t spin = 0;
        char r = '2';

        close(p1[0]);
        close(p2[0]);
        if (write(p2[1], &r, 1) != 1) {
            _exit(202);
        }
        close(p2[1]);
        for (;;) {
            ++spin;
        }
    }
    close(p2[1]);

    if (read(p1[0], &ch, 1) != 1 || ch != '1') {
        fail_step(12);
    }
    close(p1[0]);
    if (read(p2[0], &ch, 1) != 1 || ch != '2') {
        fail_step(13);
    }
    close(p2[0]);

    /* Wait across ~450 ms while both CPU spinners stay runnable on the ready queue */
    memset(&busy, 0, sizeof(busy));
    for (int iter = 0; iter < 9; ++iter) {
        struct timespec ts = {0, 50000000L};

        (void)nanosleep(&ts, NULL);
        if (getloadinfo(&busy) != 0) {
            fail_step(14);
        }
        if (busy.current_runnable > peak_runnable) {
            peak_runnable = busy.current_runnable;
        }
    }
    for (size_t i = 0; i < MICROS_LOAD_HISTORY_SLOTS; ++i) {
        if (busy.history[i] > max_hist) {
            max_hist = busy.history[i];
        }
    }
    if (
        busy.sample_count <= base.sample_count
        || peak_runnable < 3U
        || max_hist < 2U
        || busy.avg_1m <= base.avg_1m
        || busy.avg_1m < busy.avg_5m
        || busy.avg_5m < busy.avg_15m
    ) {
        fail_step(15);
    }

    /* Verify getloadavg() clamping (5 -> 3) and exact IEEE-754 binary64 ordering */
    memset(avgs, 0, sizeof(avgs));
    if (getloadavg(avgs, 5) != 3) {
        fail_step(16);
    }
    {
        uint64_t b0 = double_to_bits(avgs[0]);
        uint64_t b1 = double_to_bits(avgs[1]);
        uint64_t b2 = double_to_bits(avgs[2]);

        /* Positive finite IEEE-754 doubles compare identically as unsigned 64-bit integers. */
        if (b0 == 0 || b0 < b1 || b1 < b2) {
            fail_step(17);
        }
    }

    /* Stop spinners, reap, capture post_kill baseline, then sleep 350ms while idle:
     * verify idle ticks advance sample_count, drop runnable count below peak, and decay avg_1m! */
    if (kill(c1, SIGKILL) != 0 || kill(c2, SIGKILL) != 0) {
        fail_step(18);
    }
    if (waitpid(c1, &st, 0) != c1 || waitpid(c2, &st, 0) != c2) {
        fail_step(19);
    }
    {
        struct timespec idle_ts = {0, 350000000L};

        if (getloadinfo(&post_kill) != 0) {
            fail_step(20);
        }
        (void)nanosleep(&idle_ts, NULL);
        if (
            getloadinfo(&after) != 0
            || after.current_runnable >= peak_runnable
            || after.sample_count <= post_kill.sample_count
            || after.avg_1m >= post_kill.avg_1m
        ) {
            fail_step(20);
        }
    }

    /* 4. SOM-22: System-wide ps -e lists bootstrap services AND user processes coherently */
    {
        char *av_e[] = {"ps", "-e", NULL};

        if (run_ps_capture(av_e, ps_buf, sizeof(ps_buf)) <= 0) {
            fail_step(21);
        }
        if (
            strstr(ps_buf, "PID PPID STATE COMMAND\n") == NULL
            || strstr(ps_buf, "0 0 SVC [vm]\n") == NULL
            || strstr(ps_buf, "0 0 SVC [pm]\n") == NULL
            || strstr(ps_buf, "0 0 SVC [tty]\n") == NULL
            || strstr(ps_buf, "0 0 SVC [ramfs]\n") == NULL
            || strstr(ps_buf, "0 0 SVC [vfs]\n") == NULL
            || strstr(ps_buf, "1 0 ") == NULL
            || strstr(ps_buf, " init\n") == NULL
            || strstr(ps_buf, " sh\n") == NULL
            || strstr(ps_buf, " sysinfotest\n") == NULL
            || strstr(ps_buf, " ps\n") == NULL
        ) {
            fail_step(22);
        }
    }

    /* 5. ps -ef full format shows UID/PID/PPID/PGID/PRI/TIME/STAT/COMMAND,
     *    and ps -p 1 -o pid,rss,comm reports real live non-zero RSS for static ELF init! */
    {
        char *av_ef[] = {"ps", "-ef", NULL};
        char *av_rss[] = {"ps", "-p", "1", "-o", "pid,rss,comm", NULL};

        if (run_ps_capture(av_ef, ps_buf, sizeof(ps_buf)) <= 0) {
            fail_step(23);
        }
        if (
            strstr(ps_buf, "UID PID PPID PGID PRI TIME STAT COMMAND\n") == NULL
            || strstr(ps_buf, " [pm]\n") == NULL
            || strstr(ps_buf, " init\n") == NULL
        ) {
            fail_step(24);
        }
        if (
            run_ps_capture(av_rss, ps_buf, sizeof(ps_buf)) <= 0
            || strstr(ps_buf, "PID RSS COMMAND\n") == NULL
            || strstr(ps_buf, "1 0 init\n") != NULL
            || strstr(ps_buf, " init\n") == NULL
        ) {
            fail_step(29);
        }
    }

    /* 6. ps -p 1 -o pid,ppid,stat,comm filters strictly to PID 1 */
    {
        char *av_p1[] = {"ps", "-p", "1", "-o", "pid,ppid,stat,comm", NULL};

        if (run_ps_capture(av_p1, ps_buf, sizeof(ps_buf)) <= 0) {
            fail_step(25);
        }
        if (
            strstr(ps_buf, "PID PPID STAT COMMAND\n") == NULL
            || strstr(ps_buf, "1 0 ") == NULL
            || strstr(ps_buf, " init\n") == NULL
            || strstr(ps_buf, "[vm]") != NULL
            || strstr(ps_buf, " sh\n") != NULL
        ) {
            fail_step(26);
        }
    }

    /* 7. Default 0-arg ps remains backwards-compatible (PM-owned apps only, no services) */
    {
        char *av_def[] = {"ps", NULL};

        if (run_ps_capture(av_def, ps_buf, sizeof(ps_buf)) <= 0) {
            fail_step(27);
        }
        if (
            strstr(ps_buf, "PID PPID STATE COMMAND\n") == NULL
            || strstr(ps_buf, "1 0 RUN init\n") == NULL
            || strstr(ps_buf, "[vm]") != NULL
        ) {
            fail_step(28);
        }
    }

    printf("MICROS_SYSINFO_PROBE_PASS\n");
    return 0;
}
