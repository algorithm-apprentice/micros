#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_vtalrm_hits;
static volatile sig_atomic_t g_prof_hits;
static volatile uint64_t g_trace_word = UINT64_C(0x1122334455667788);
static uint8_t g_core_buf[4096];

static void on_vtalrm(int sig)
{
    (void)sig;
    ++g_vtalrm_hits;
}

static void on_prof(int sig)
{
    (void)sig;
    ++g_prof_hits;
}

static void fail_step(int code)
{
    printf("PTRACE_COREDUMP_FAIL step=%d errno=%d\n", code, errno);
    _exit(code);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static uint64_t run_ebreak_probe(uint64_t in_a0, uint64_t *ebreak_pc_out)
{
    register uint64_t reg_a0 __asm__("a0") = in_a0;
    uint64_t pc_val = 0;

    __asm__ volatile(
        "lla %1, 1f\n"
        ".option push\n"
        ".option norvc\n"
        "1: ebreak\n"
        ".option pop\n"
        : "+r"(reg_a0), "=r"(pc_val)
        :
        : "memory"
    );
    *ebreak_pc_out = pc_val;
    return reg_a0;
}

static __attribute__((noinline)) void test_ptrace_traceme_ebreak_and_exec(void)
{
    int pfd[2];
    pid_t pid;
    int st = 0;
    struct ptrace_regs regs;
    struct rusage ru;
    uint64_t ebreak_pc = 0;
    long peeked;

    if (pipe(pfd) != 0) {
        fail_step(10);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(11);
    }
    if (pid == 0) {
        uint64_t local_pc = 0;
        uint64_t out_a0;
        char *exec_argv[3] = {"/sbin/ptracetest", "--exec-child", NULL};

        close(pfd[0]);
        /* Touch g_trace_word in private writable page before stop. */
        g_trace_word = UINT64_C(0x1122334455667788);
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0) {
            _exit(201);
        }
        /* Duplicate TRACEME must fail with EPERM */
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != -1 || errno != EPERM) {
            _exit(202);
        }
        if (raise(SIGSTOP) != 0) {
            _exit(203);
        }
        out_a0 = run_ebreak_probe(UINT64_C(0x1234), &local_pc);
        if (out_a0 != UINT64_C(0x5678)
            || g_trace_word != UINT64_C(0xdeadbeefcafebabe)) {
            _exit(204);
        }
        if (write(pfd[1], &local_pc, sizeof(local_pc)) != (ssize_t)sizeof(local_pc)) {
            _exit(205);
        }
        close(pfd[1]);
        execv("/sbin/ptracetest", exec_argv);
        _exit(206);
    }
    close(pfd[1]);

    /* 1. Observe SIGSTOP without WUNTRACED */
    if (waitpid(pid, &st, 0) != pid || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGSTOP) {
        fail_step(12);
    }
    /* Negative: unmapped PEEKDATA returns -1 with EIO */
    errno = 0;
    if (ptrace(PTRACE_PEEKDATA, pid, (void *)(uintptr_t)0x40f00000, NULL) != -1
        || errno != EIO) {
        fail_step(13);
    }
    /* Resume into real RISC-V64 ebreak */
    if (ptrace(PTRACE_CONT, pid, NULL, NULL) != 0) {
        fail_step(14);
    }
    /* 2. Observe hardware SIGTRAP (scause=3) */
    if (waitpid(pid, &st, 0) != pid || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTRAP) {
        fail_step(15);
    }
    memset(&regs, 0, sizeof(regs));
    if (ptrace(PTRACE_GETREGS, pid, NULL, &regs) != 0) {
        fail_step(16);
    }
    if (regs.a0 != UINT64_C(0x1234) || regs.sepc < UINT64_C(0x40000000)) {
        fail_step(17);
    }
    ebreak_pc = regs.sepc;
    /* PEEKDATA at ebreak_pc reads uncompressed RISC-V ebreak opcode (0x00100073),
     * and POKEDATA into read-only .text fails with EIO without corrupting memory. */
    errno = 0;
    peeked = ptrace(PTRACE_PEEKDATA, pid, (void *)(uintptr_t)ebreak_pc, NULL);
    if (errno != 0 || ((uint32_t)(uint64_t)peeked != UINT32_C(0x00100073))) {
        fail_step(171);
    }
    errno = 0;
    if (ptrace(PTRACE_POKEDATA, pid, (void *)(uintptr_t)ebreak_pc, NULL) != -1
        || errno != EIO) {
        fail_step(172);
    }
    /* PEEKDATA & POKEDATA on child's global variable */
    errno = 0;
    peeked = ptrace(PTRACE_PEEKDATA, pid, (void *)&g_trace_word, NULL);
    if (errno != 0 || (uint64_t)peeked != UINT64_C(0x1122334455667788)) {
        fail_step(18);
    }
    if (ptrace(PTRACE_POKEDATA, pid, (void *)&g_trace_word,
               (void *)(uintptr_t)UINT64_C(0xdeadbeefcafebabe)) != 0) {
        fail_step(19);
    }
    /* Patch a0 = 0x5678 and advance sepc past 4-byte uncompressed ebreak */
    regs.a0 = UINT64_C(0x5678);
    regs.sepc += 4U;
    if (ptrace(PTRACE_SETREGS, pid, NULL, &regs) != 0) {
        fail_step(20);
    }
    if (ptrace(PTRACE_CONT, pid, NULL, NULL) != 0) {
        fail_step(21);
    }
    /* 3. Observe exec() SIGTRAP stop and verify ebreak PC matched */
    if (waitpid(pid, &st, 0) != pid || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTRAP) {
        fail_step(22);
    }
    uint64_t reported_pc = 0;
    if (read(pfd[0], &reported_pc, sizeof(reported_pc)) != (ssize_t)sizeof(reported_pc)
        || reported_pc != ebreak_pc) {
        fail_step(23);
    }
    close(pfd[0]);
    if (ptrace(PTRACE_CONT, pid, NULL, NULL) != 0) {
        fail_step(24);
    }
    memset(&ru, 0, sizeof(ru));
    if (wait4(pid, &st, 0, &ru) != pid
        || !WIFEXITED(st) || WEXITSTATUS(st) != 77
        || ru.ru_maxrss <= 0) {
        fail_step(25);
    }
}

static __attribute__((noinline)) void test_ptrace_attach_detach_kill_and_tracer_exit(void)
{
    int pfd[2];
    int pfd2[2];
    pid_t c1;
    pid_t c2;
    pid_t tracer;
    int st = 0;
    char ch = 0;

    /* Negative authority: self, init (PID 1), nonexistent PID */
    if (ptrace(PTRACE_ATTACH, getpid(), NULL, NULL) != -1 || errno != EPERM) {
        fail_step(30);
    }
    if (ptrace(PTRACE_ATTACH, 1, NULL, NULL) != -1 || errno != EPERM) {
        fail_step(31);
    }
    if (ptrace(PTRACE_ATTACH, 99999, NULL, NULL) != -1 || errno != ESRCH) {
        fail_step(32);
    }

    /* PTRACE_ATTACH + SIGSTOP + PTRACE_DETACH */
    if (pipe(pfd) != 0) {
        fail_step(33);
    }
    c1 = fork();
    if (c1 < 0) {
        fail_step(34);
    }
    if (c1 == 0) {
        char buf = 0;
        close(pfd[1]);
        if (read(pfd[0], &buf, 1) == 1 && buf == 'G') {
            _exit(33);
        }
        _exit(34);
    }
    close(pfd[0]);
    if (ptrace(PTRACE_ATTACH, c1, NULL, NULL) != 0) {
        fail_step(35);
    }
    if (waitpid(c1, &st, 0) != c1 || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGSTOP) {
        fail_step(36);
    }
    if (ptrace(PTRACE_DETACH, c1, NULL, NULL) != 0) {
        fail_step(37);
    }
    ch = 'G';
    if (write(pfd[1], &ch, 1) != 1) {
        fail_step(38);
    }
    close(pfd[1]);
    if (waitpid(c1, &st, 0) != c1 || !WIFEXITED(st) || WEXITSTATUS(st) != 33) {
        fail_step(39);
    }

    /* PTRACE_ATTACH + PTRACE_KILL */
    c2 = fork();
    if (c2 < 0) {
        fail_step(40);
    }
    if (c2 == 0) {
        for (;;) {
            struct timespec ts = {0, 20000000};
            (void)nanosleep(&ts, NULL);
        }
    }
    if (ptrace(PTRACE_ATTACH, c2, NULL, NULL) != 0) {
        fail_step(41);
    }
    if (waitpid(c2, &st, 0) != c2 || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGSTOP) {
        fail_step(42);
    }
    if (ptrace(PTRACE_KILL, c2, NULL, NULL) != 0) {
        fail_step(43);
    }
    if (waitpid(c2, &st, 0) != c2 || !WIFSIGNALED(st) || WTERMSIG(st) != SIGKILL) {
        fail_step(44);
    }

    /* Tracer exits while non-parent tracee is stopped -> PM auto-detaches & resumes tracee! */
    if (pipe(pfd) != 0 || pipe(pfd2) != 0) {
        fail_step(45);
    }
    c1 = fork();
    if (c1 < 0) {
        fail_step(46);
    }
    if (c1 == 0) {
        char go = 0;
        close(pfd[1]);
        close(pfd2[0]);
        if (read(pfd[0], &go, 1) == 1 && go == 'W') {
            char ok = 'R';
            (void)write(pfd2[1], &ok, 1);
            _exit(0);
        }
        _exit(1);
    }
    close(pfd[0]);
    close(pfd2[1]);
    tracer = fork();
    if (tracer < 0) {
        fail_step(47);
    }
    if (tracer == 0) {
        int tst = 0;
        close(pfd[1]);
        close(pfd2[0]);
        if (ptrace(PTRACE_ATTACH, c1, NULL, NULL) != 0) {
            _exit(91);
        }
        if (waitpid(c1, &tst, 0) != c1 || !WIFSTOPPED(tst) || WSTOPSIG(tst) != SIGSTOP) {
            _exit(92);
        }
        /* Exit WITHOUT detaching -> PM must auto-detach and resume c1! */
        _exit(0);
    }
    if (waitpid(tracer, &st, 0) != tracer || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fail_step(48);
    }
    ch = 'W';
    if (write(pfd[1], &ch, 1) != 1) {
        fail_step(49);
    }
    close(pfd[1]);
    ch = 0;
    if (read(pfd2[0], &ch, 1) != 1 || ch != 'R') {
        fail_step(50);
    }
    close(pfd2[0]);
    if (waitpid(c1, &st, 0) != c1 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fail_step(51);
    }
}

static __attribute__((noinline)) void test_rusage_times_and_cpu_itimers(void)
{
    pid_t pid;
    int st = 0;
    struct rusage self_ru;
    struct rusage child_ru;
    struct rusage w4_ru;
    struct tms tms_buf;
    struct sigaction sa;
    struct itimerval it;

    pid = fork();
    if (pid < 0) {
        fail_step(60);
    }
    if (pid == 0) {
        volatile uint64_t acc = 0;
        for (uint64_t i = 0; i < 400000U; ++i) {
            acc += i;
        }
        /* Perform real kernel/IPC syscalls (getppid) so kernel/system CPU time is substantial. */
        for (int s = 0; s < 100; ++s) {
            (void)getppid();
        }
        _exit((int)(acc & 0x1fU));
    }
    memset(&w4_ru, 0, sizeof(w4_ru));
    if (wait4(pid, &st, 0, &w4_ru) != pid || !WIFEXITED(st)) {
        fail_step(61);
    }
    uint64_t w4_utime_us = (uint64_t)w4_ru.ru_utime.tv_sec * 1000000U
        + (uint64_t)w4_ru.ru_utime.tv_usec;
    uint64_t w4_stime_us = (uint64_t)w4_ru.ru_stime.tv_sec * 1000000U
        + (uint64_t)w4_ru.ru_stime.tv_usec;
    if (w4_utime_us == 0 || w4_stime_us == 0 || w4_ru.ru_maxrss <= 0 || w4_ru.ru_nvcsw <= 0) {
        fail_step(62);
    }
    memset(&child_ru, 0, sizeof(child_ru));
    memset(&self_ru, 0, sizeof(self_ru));
    if (getrusage(RUSAGE_CHILDREN, &child_ru) != 0 || getrusage(RUSAGE_SELF, &self_ru) != 0) {
        fail_step(63);
    }
    uint64_t ch_utime_us = (uint64_t)child_ru.ru_utime.tv_sec * 1000000U
        + (uint64_t)child_ru.ru_utime.tv_usec;
    uint64_t ch_stime_us = (uint64_t)child_ru.ru_stime.tv_sec * 1000000U
        + (uint64_t)child_ru.ru_stime.tv_usec;
    uint64_t self_stime_us = (uint64_t)self_ru.ru_stime.tv_sec * 1000000U
        + (uint64_t)self_ru.ru_stime.tv_usec;
    if (ch_utime_us < w4_utime_us || ch_stime_us < w4_stime_us
        || self_stime_us == 0 || child_ru.ru_maxrss < w4_ru.ru_maxrss
        || self_ru.ru_maxrss <= 0 || self_ru.ru_nvcsw <= 0) {
        fail_step(64);
    }
    if (times(&tms_buf) == (clock_t)-1) {
        fail_step(65);
    }
    /* Verify monotonic peak RSS (M7) across mmap + touch 4 pages + munmap! */
    long base_rss = self_ru.ru_maxrss;
    uint8_t *big = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (big == MAP_FAILED) {
        fail_step(651);
    }
    for (size_t off = 0; off < 16384; off += 4096) {
        big[off] = (uint8_t)(off >> 12);
    }
    if (munmap(big, 16384) != 0) {
        fail_step(652);
    }
    if (getrusage(RUSAGE_SELF, &self_ru) != 0 || self_ru.ru_maxrss < base_rss + 16) {
        fail_step(653);
    }
    /* Verify setrlimit(RLIMIT_NOFILE) persists lowered limits (M8) */
    {
        struct rlimit orig_nf;
        struct rlimit set_nf = {8, 12};
        struct rlimit got_nf;

        if (getrlimit(RLIMIT_NOFILE, &orig_nf) != 0 || orig_nf.rlim_max != OPEN_MAX) {
            fail_step(654);
        }
        if (setrlimit(RLIMIT_NOFILE, &set_nf) != 0
            || getrlimit(RLIMIT_NOFILE, &got_nf) != 0
            || got_nf.rlim_cur != 8 || got_nf.rlim_max != 12) {
            fail_step(655);
        }
        /* Restore original RLIMIT_NOFILE as root */
        if (setrlimit(RLIMIT_NOFILE, &orig_nf) != 0) {
            fail_step(656);
        }
    }

    /* ITIMER_VIRTUAL -> SIGVTALRM and ITIMER_PROF -> SIGPROF (syscall-heavy!) */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_vtalrm;
    if (sigaction(SIGVTALRM, &sa, NULL) != 0) {
        fail_step(66);
    }
    sa.sa_handler = on_prof;
    if (sigaction(SIGPROF, &sa, NULL) != 0) {
        fail_step(67);
    }
    memset(&it, 0, sizeof(it));
    it.it_value.tv_usec = 10000; /* 10 ms user CPU */
    if (setitimer(ITIMER_VIRTUAL, &it, NULL) != 0) {
        fail_step(68);
    }
    for (volatile uint64_t spin = 0; spin < 50000000U && g_vtalrm_hits == 0; ++spin) {
    }
    if (g_vtalrm_hits == 0) {
        fail_step(69);
    }
    it.it_value.tv_usec = 10000; /* 10 ms user+sys CPU */
    if (setitimer(ITIMER_PROF, &it, NULL) != 0) {
        fail_step(70);
    }
    for (int s = 0; s < 50000 && g_prof_hits == 0; ++s) {
        (void)getppid();
    }
    if (g_prof_hits == 0) {
        fail_step(71);
    }
}

static __attribute__((noinline)) void test_coredump_lifecycle(void)
{
    struct rlimit rl;
    pid_t pid;
    int st = 0;
    int fd;
    ssize_t n;

    if (mkdir("/tmp_core", 0755) != 0 || chdir("/tmp_core") != 0) {
        fail_step(80);
    }
    if (getrlimit(RLIMIT_CORE, &rl) != 0 || rl.rlim_cur != 0 || rl.rlim_max != 65536) {
        fail_step(81);
    }

    /* 1. RLIMIT_CORE == 0 -> SIGABRT produces NO core dump (!WCOREDUMP) */
    pid = fork();
    if (pid < 0) {
        fail_step(82);
    }
    if (pid == 0) {
        (void)raise(SIGABRT);
        _exit(1);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st)
        || WTERMSIG(st) != SIGABRT || WCOREDUMP(st)) {
        fail_step(83);
    }
    if (open("/tmp_core/core", O_RDONLY) >= 0) {
        fail_step(84);
    }

    /* 2. RLIMIT_CORE = 4096 + real hardware SIGSEGV -> valid RISC-V64 ELF64 ET_CORE + WCOREDUMP! */
    pid = fork();
    if (pid < 0) {
        fail_step(85);
    }
    if (pid == 0) {
        struct rlimit enable = {4096, 65536};
        volatile uint64_t stack_sentinel = UINT64_C(0x55aa66bb77cc88dd);
        volatile uint64_t *bad = (volatile uint64_t *)0;

        if (setrlimit(RLIMIT_CORE, &enable) != 0) {
            _exit(210);
        }
        (void)stack_sentinel;
        *bad = 1;
        _exit(211);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st)
        || WTERMSIG(st) != SIGSEGV || !WCOREDUMP(st)) {
        fail_step(86);
    }
    fd = open("/tmp_core/core", O_RDONLY);
    if (fd < 0) {
        fail_step(87);
    }
    n = read(fd, g_core_buf, sizeof(g_core_buf));
    close(fd);
    if (n < 516) {
        fail_step(88);
    }
    /* Verify standard ELF64 RISC-V64 ET_CORE header, PT_NOTE (NT_PRSTATUS), & PT_LOAD stack! */
    if (
        g_core_buf[0] != 0x7f || g_core_buf[1] != 'E' || g_core_buf[2] != 'L' || g_core_buf[3] != 'F'
        || g_core_buf[4] != 2 || g_core_buf[5] != 1
        || rd16(&g_core_buf[16]) != 4 /* ET_CORE */
        || rd16(&g_core_buf[18]) != 243 /* EM_RISCV */
        || rd16(&g_core_buf[56]) != 2 /* PT_NOTE + PT_LOAD */
    ) {
        fail_step(89);
    }
    uint64_t note_off = rd64(&g_core_buf[64 + 8]);
    uint64_t load_off = rd64(&g_core_buf[64 + 56 + 8]);
    uint64_t load_sz = rd64(&g_core_buf[64 + 56 + 32]);
    if (
        rd32(&g_core_buf[64]) != 4 /* PT_NOTE */
        || rd32(&g_core_buf[64 + 56]) != 1 /* PT_LOAD */
        || note_off + 340 > (uint64_t)n
        || load_off + load_sz > (uint64_t)n
        || rd32(&g_core_buf[note_off + 8]) != 1 /* NT_PRSTATUS */
        || memcmp(&g_core_buf[note_off + 12], "CORE", 4) != 0
        || rd32(&g_core_buf[note_off + 20 + 4]) != (uint32_t)SIGSEGV
        || rd64(&g_core_buf[note_off + 20 + 8]) != (uint64_t)pid
        || rd64(&g_core_buf[note_off + 20 + 56 + 256]) < UINT64_C(0x40000000) /* crashing sepc */
    ) {
        fail_step(90);
    }
    /* Scan captured PT_LOAD stack segment for stack_sentinel 0x55aa66bb77cc88dd */
    bool found_sentinel = false;
    for (uint64_t off = 0; off + 8 <= load_sz; off += 8) {
        if (rd64(&g_core_buf[load_off + off]) == UINT64_C(0x55aa66bb77cc88dd)) {
            found_sentinel = true;
            break;
        }
    }
    if (!found_sentinel) {
        fail_step(91);
    }

    /* 3. Symlink refusal (O_NOFOLLOW): ./core -> victim leaves victim untouched and !WCOREDUMP */
    if (unlink("/tmp_core/core") != 0) {
        fail_step(92);
    }
    fd = open("/tmp_core/victim", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0 || write(fd, "KEEP", 4) != 4 || close(fd) != 0) {
        fail_step(93);
    }
    if (symlink("/tmp_core/victim", "/tmp_core/core") != 0) {
        fail_step(94);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(95);
    }
    if (pid == 0) {
        struct rlimit enable = {4096, 65536};
        (void)setrlimit(RLIMIT_CORE, &enable);
        (void)raise(SIGABRT);
        _exit(1);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st)
        || WTERMSIG(st) != SIGABRT || WCOREDUMP(st)) {
        fail_step(96);
    }
    char vbuf[8] = {0};
    fd = open("/tmp_core/victim", O_RDONLY);
    if (fd < 0 || read(fd, vbuf, sizeof(vbuf)) != 4 || memcmp(vbuf, "KEEP", 4) != 0) {
        fail_step(97);
    }
    close(fd);
    if (unlink("/tmp_core/core") != 0 || unlink("/tmp_core/victim") != 0) {
        fail_step(98);
    }

    /* 3b. Foreign regular file ./core owned by uid 1000 -> root crash refuses (!WCOREDUMP)
     * and leaves foreign file untouched! (H2) */
    fd = open("/tmp_core/core", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0 || write(fd, "USER", 4) != 4 || close(fd) != 0) {
        fail_step(981);
    }
    if (chown("/tmp_core/core", 1000, 1000) != 0) {
        fail_step(982);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(983);
    }
    if (pid == 0) {
        struct rlimit enable = {4096, 65536};
        (void)setrlimit(RLIMIT_CORE, &enable);
        (void)raise(SIGABRT);
        _exit(1);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st)
        || WTERMSIG(st) != SIGABRT || WCOREDUMP(st)) {
        fail_step(984);
    }
    memset(vbuf, 0, sizeof(vbuf));
    fd = open("/tmp_core/core", O_RDONLY);
    if (fd < 0 || read(fd, vbuf, sizeof(vbuf)) != 4 || memcmp(vbuf, "USER", 4) != 0) {
        fail_step(985);
    }
    close(fd);
    if (unlink("/tmp_core/core") != 0) {
        fail_step(986);
    }

    /* 4. Non-root rlim_max raise rejected (EPERM) & non-dumpable set-UID mismatch refuses core */
    pid = fork();
    if (pid < 0) {
        fail_step(99);
    }
    if (pid == 0) {
        struct rlimit enable = {4096, 65536};
        struct rlimit bad_raise = {4096, 131072};

        if (setrlimit(RLIMIT_CORE, &enable) != 0) {
            _exit(220);
        }
        /* seteuid(1000) keeps ruid=0, euid=1000 -> non-root & non-dumpable! */
        if (seteuid(1000) != 0) {
            _exit(221);
        }
        if (setrlimit(RLIMIT_CORE, &bad_raise) != -1 || errno != EPERM) {
            _exit(222);
        }
        (void)raise(SIGABRT);
        _exit(223);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st)
        || WTERMSIG(st) != SIGABRT || WCOREDUMP(st)) {
        fail_step(100);
    }

    if (chdir("/") != 0 || rmdir("/tmp_core") != 0) {
        fail_step(101);
    }
}

static const uint64_t g_rodata_sentinel = UINT64_C(0x13579bdf2468ace0);

static __attribute__((noinline)) int poketext_target(int x)
{
    return x * 2 + 2;
}

static __attribute__((noinline)) void test_ptrace_syscall_and_poketext(void)
{
    int pfd[2];
    pid_t pid;
    int st = 0;
    struct ptrace_regs regs;
    unsigned long ev = 0;
    uint32_t entry_count = 0;
    uint32_t exit_count = 0;
    bool saw_vfs_write = false;
    uint64_t fn_addr = (uint64_t)(uintptr_t)&poketext_target;
    uint64_t orig_word = 0;
    uint64_t patched_word = 0;
    long peeked;
    char ch = 0;
    void *shared_rx;

    /* Prepare a COW-shared R+X page across fork() to prove PTRACE_POKETEXT rejects VM_SHARED frames! */
    shared_rx = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (shared_rx == MAP_FAILED) {
        fail_step(109);
    }
    *(uint32_t *)shared_rx = UINT32_C(0x00008067); /* ret */
    if (mprotect(shared_rx, 4096, PROT_READ | PROT_EXEC) != 0) {
        fail_step(1091);
    }

    if (pipe(pfd) != 0) {
        fail_step(110);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(111);
    }
    if (pid == 0) {
        close(pfd[0]);
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0) {
            _exit(230);
        }
        if (raise(SIGSTOP) != 0) {
            _exit(231);
        }
        /* Two clean syscalls observed via PTRACE_SYSCALL, then software breakpoint in poketext_target! */
        if (write(pfd[1], "Z", 1) != 1) {
            _exit(232);
        }
        (void)getpid();
        close(pfd[1]);
        _exit(poketext_target(20));
    }
    close(pfd[1]);

    if (waitpid(pid, &st, 0) != pid || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGSTOP) {
        fail_step(112);
    }
    /* Invalid option bit rejected with EINVAL; O_TRACESYSGOOD accepted! */
    errno = 0;
    if (ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)(uintptr_t)0x2) != -1 || errno != EINVAL) {
        fail_step(113);
    }
    if (ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)(uintptr_t)PTRACE_O_TRACESYSGOOD) != 0) {
        fail_step(114);
    }
    /* W^X-safe PTRACE_POKETEXT on R+X .text succeeds; POKEDATA on .text and POKETEXT on .rodata fail with EIO! */
    errno = 0;
    peeked = ptrace(PTRACE_PEEKTEXT, pid, (void *)(uintptr_t)fn_addr, NULL);
    if (errno != 0) {
        fail_step(115);
    }
    orig_word = (uint64_t)peeked;
    errno = 0;
    if (ptrace(PTRACE_POKEDATA, pid, (void *)(uintptr_t)fn_addr, (void *)(uintptr_t)orig_word) != -1
        || errno != EIO) {
        fail_step(116);
    }
    errno = 0;
    if (ptrace(PTRACE_POKETEXT, pid, (void *)(uintptr_t)&g_rodata_sentinel, (void *)(uintptr_t)0) != -1
        || errno != EIO) {
        fail_step(117);
    }
    /* ADR-0279 (M28): PTRACE_POKETEXT on a COW-shared R+X page breaks COW via PM -> VM
     * VM_CONTROL_COW_BREAK, isolating the tracee without corrupting the parent's page! */
    errno = 0;
    if (ptrace(PTRACE_POKETEXT, pid, shared_rx, (void *)(uintptr_t)UINT64_C(0x0000000000009002)) != 0) {
        fail_step(1171);
    }
    if (*(const volatile uint32_t *)shared_rx != UINT32_C(0x00008067)) {
        fail_step(1172);
    }
    /* Plant 2-byte compressed RISC-V c.ebreak (0x9002) at poketext_target entry! */
    patched_word = (orig_word & ~UINT64_C(0xffff)) | UINT64_C(0x9002);
    if (ptrace(PTRACE_POKETEXT, pid, (void *)(uintptr_t)fn_addr, (void *)(uintptr_t)patched_word) != 0) {
        fail_step(118);
    }

    /* Trace syscalls until child hits the software breakpoint at poketext_target! */
    for (;;) {
        if (ptrace(PTRACE_SYSCALL, pid, NULL, NULL) != 0) {
            fail_step(119);
        }
        if (waitpid(pid, &st, 0) != pid) {
            fail_step(120);
        }
        if (!WIFSTOPPED(st)) {
            fail_step(121);
        }
        ev = 99;
        if (ptrace(PTRACE_GETEVENTMSG, pid, NULL, &ev) != 0) {
            fail_step(122);
        }
        if (WSTOPSIG(st) == (SIGTRAP | 0x80)) {
            memset(&regs, 0, sizeof(regs));
            if (ptrace(PTRACE_GETREGS, pid, NULL, &regs) != 0) {
                fail_step(123);
            }
            if (ev == PTRACE_SYSCALL_INFO_ENTRY) {
                ++entry_count;
                if (regs.a7 == 3U && regs.a1 >= UINT64_C(0x40000000)) {
                    errno = 0;
                    long hdr = ptrace(PTRACE_PEEKDATA, pid, (void *)(uintptr_t)regs.a1, NULL);

                    if (errno == 0 && (uint32_t)((uint64_t)hdr >> 32) == UINT32_C(0x00040004)) {
                        saw_vfs_write = true;
                    }
                }
            } else if (ev == PTRACE_SYSCALL_INFO_EXIT) {
                ++exit_count;
            } else {
                fail_step(124);
            }
            if (entry_count > 128U) {
                fail_step(125);
            }
        } else if (WSTOPSIG(st) == SIGTRAP && ev == PTRACE_SYSCALL_INFO_NONE) {
            memset(&regs, 0, sizeof(regs));
            if (ptrace(PTRACE_GETREGS, pid, NULL, &regs) != 0) {
                fail_step(126);
            }
            if (regs.sepc != fn_addr || regs.a0 != 20U) {
                fail_step(127);
            }
            /* Restore original instruction and continue to exit(42)! */
            if (ptrace(PTRACE_POKETEXT, pid, (void *)(uintptr_t)fn_addr, (void *)(uintptr_t)orig_word) != 0) {
                fail_step(128);
            }
            if (ptrace(PTRACE_CONT, pid, NULL, NULL) != 0) {
                fail_step(129);
            }
            break;
        } else {
            fail_step(130);
        }
    }
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 42) {
        fail_step(131);
    }
    if (read(pfd[0], &ch, 1) != 1 || ch != 'Z' || close(pfd[0]) != 0) {
        fail_step(132);
    }
    if (entry_count < 3U || exit_count < 3U || entry_count != exit_count || !saw_vfs_write) {
        fail_step(133);
    }
    if (munmap(shared_rx, 4096) != 0) {
        fail_step(134);
    }
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--exec-child") == 0) {
        return 77;
    }
    test_ptrace_traceme_ebreak_and_exec();
    test_ptrace_attach_detach_kill_and_tracer_exit();
    test_rusage_times_and_cpu_itimers();
    test_ptrace_syscall_and_poketext();
    test_coredump_lifecycle();
    printf("MICROS_PTRACE_COREDUMP_PROBE_PASS\n");
    return 0;
}
