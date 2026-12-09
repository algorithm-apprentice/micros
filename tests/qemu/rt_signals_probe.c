#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wordexp.h>

static volatile sig_atomic_t g_rt_handler_hits;
static volatile sig_atomic_t g_rt_handler_signo;
static volatile sig_atomic_t g_rt_handler_code;
static volatile sig_atomic_t g_rt_handler_val;
static volatile pid_t g_rt_handler_pid;

static void rt_siginfo_handler(int signo, siginfo_t *info, void *ucontext)
{
    (void)ucontext;
    g_rt_handler_signo = signo;
    if (info != NULL) {
        g_rt_handler_code = info->si_code;
        g_rt_handler_val = info->si_value.sival_int;
        g_rt_handler_pid = info->si_pid;
    }
    ++g_rt_handler_hits;
}

static pthread_mutex_t g_cb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cb_cond = PTHREAD_COND_INITIALIZER;
static int g_timer_cb_val;
static int g_timer_cb_hits;
static int g_mq_cb_val;
static int g_mq_cb_hits;

static void timer_thread_cb(union sigval sv)
{
    (void)pthread_mutex_lock(&g_cb_lock);
    g_timer_cb_val = sv.sival_int;
    ++g_timer_cb_hits;
    (void)pthread_cond_broadcast(&g_cb_cond);
    (void)pthread_mutex_unlock(&g_cb_lock);
}

static void mq_thread_cb(union sigval sv)
{
    (void)pthread_mutex_lock(&g_cb_lock);
    g_mq_cb_val = sv.sival_int;
    ++g_mq_cb_hits;
    (void)pthread_cond_broadcast(&g_cb_cond);
    (void)pthread_mutex_unlock(&g_cb_lock);
}

struct sigwait_worker_args {
    pthread_t target;
    int signo;
};

static void *sigwait_sender_worker(void *arg)
{
    struct sigwait_worker_args *a = (struct sigwait_worker_args *)arg;
    struct timespec ts = {0, 5000000L};

    (void)nanosleep(&ts, NULL);
    (void)pthread_kill(a->target, a->signo);
    return NULL;
}

static void *robust_abandon_worker(void *arg)
{
    pthread_mutex_t *m = (pthread_mutex_t *)arg;

    if (pthread_mutex_lock(m) != 0) {
        return (void *)(uintptr_t)1;
    }
    /* Intentionally exit without unlocking to trigger EOWNERDEAD. */
    return NULL;
}

static int check_rt_signals(void)
{
    sigset_t set;
    sigset_t old_mask;
    sigset_t pending;
    siginfo_t info;
    union sigval sv;
    struct timespec zero_ts = {0, 0};
    struct timespec short_ts = {0, 5000000L};
    struct sigaction sa;
    pid_t child;
    int status = 0;

    if (_POSIX_REALTIME_SIGNALS != 202405L) return 1;
    if (sysconf(_SC_REALTIME_SIGNALS) != 202405L) return 2;
    if (SIGRTMAX - SIGRTMIN < 7) return 3;

    /* Block SIGRTMIN, SIGRTMIN+1, SIGRTMIN+2, SIGRTMIN+3, SIGRTMIN+4 */
    (void)sigemptyset(&set);
    for (int i = 0; i < 5; ++i) {
        if (sigaddset(&set, SIGRTMIN + i) != 0) return 4;
    }
    if (sigprocmask(SIG_BLOCK, &set, &old_mask) != 0) return 5;

    /* Queue SIGRTMIN+2 (202), SIGRTMIN (101), SIGRTMIN (102) */
    memset(&sv, 0, sizeof(sv));
    sv.sival_int = 202;
    if (sigqueue(getpid(), SIGRTMIN + 2, sv) != 0) return 6;
    sv.sival_int = 101;
    if (sigqueue(getpid(), SIGRTMIN, sv) != 0) return 7;
    sv.sival_int = 102;
    if (sigqueue(getpid(), SIGRTMIN, sv) != 0) return 8;

    /* sigpending must report SIGRTMIN and SIGRTMIN+2 */
    (void)sigemptyset(&pending);
    if (sigpending(&pending) != 0) return 9;
    if (sigismember(&pending, SIGRTMIN) != 1 || sigismember(&pending, SIGRTMIN + 2) != 1
        || sigismember(&pending, SIGRTMIN + 1) != 0) {
        return 10;
    }

    /* sigwaitinfo: lowest signo first (SIGRTMIN), then strict FIFO (101 -> 102 -> 202) */
    if (sigwaitinfo(&set, &info) != SIGRTMIN || info.si_code != SI_QUEUE
        || info.si_value.sival_int != 101 || info.si_pid != getpid()
        || info.si_uid != getuid()) {
        return 11;
    }
    if (sigwaitinfo(&set, &info) != SIGRTMIN || info.si_code != SI_QUEUE
        || info.si_value.sival_int != 102) {
        return 12;
    }
    if (sigwaitinfo(&set, &info) != SIGRTMIN + 2 || info.si_code != SI_QUEUE
        || info.si_value.sival_int != 202) {
        return 13;
    }

    /* kill() also preserves SI_USER sender pid and real uid via sigwaitinfo */
    if (kill(getpid(), SIGRTMIN + 2) != 0) return 130;
    if (sigwaitinfo(&set, &info) != SIGRTMIN + 2 || info.si_code != SI_USER
        || info.si_pid != getpid() || info.si_uid != getuid()) {
        return 131;
    }

    /* sigtimedwait timeout -> EAGAIN */
    errno = 0;
    if (sigtimedwait(&set, &info, &zero_ts) != -1 || errno != EAGAIN) return 14;
    errno = 0;
    if (sigtimedwait(&set, &info, &short_ts) != -1 || errno != EAGAIN) return 15;

    /* Asynchronous SA_SIGINFO delivery from forked child via sigqueue */
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = rt_siginfo_handler;
    sa.sa_flags = SA_SIGINFO;
    (void)sigemptyset(&sa.sa_mask);
    if (sigaction(SIGRTMIN + 1, &sa, NULL) != 0) return 16;

    {
        sigset_t unblk;

        (void)sigemptyset(&unblk);
        (void)sigaddset(&unblk, SIGRTMIN + 1);
        if (sigprocmask(SIG_UNBLOCK, &unblk, NULL) != 0) return 17;
    }

    child = fork();
    if (child < 0) return 18;
    if (child == 0) {
        union sigval csv = {0};

        csv.sival_int = 4242;
        if (sigqueue(getppid(), SIGRTMIN + 1, csv) != 0) {
            _exit(2);
        }
        _exit(0);
    }
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) return 19;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 20;
    if (g_rt_handler_hits != 1 || g_rt_handler_signo != SIGRTMIN + 1
        || g_rt_handler_code != SI_QUEUE || g_rt_handler_val != 4242
        || g_rt_handler_pid != child) {
        return 21;
    }

    /* sigwait() woken by pthread_kill() from worker thread */
    {
        sigset_t wset;
        pthread_t th;
        struct sigwait_worker_args wa = {.target = pthread_self(), .signo = SIGRTMIN};
        int got_sig = 0;

        (void)sigemptyset(&wset);
        (void)sigaddset(&wset, SIGRTMIN);
        if (pthread_create(&th, NULL, sigwait_sender_worker, &wa) != 0) return 22;
        if (sigwait(&wset, &got_sig) != 0 || got_sig != SIGRTMIN) return 23;
        if (pthread_join(th, NULL) != 0) return 24;
    }

    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return 0;
}

static int check_sigev_timers_and_mq(void)
{
    /* 1. SIGEV_SIGNAL timer with sigev_value -> SI_TIMER */
    sigset_t tset;
    sigset_t old_mask;
    siginfo_t info;
    struct sigevent sev;
    timer_t tid_sig = 0;
    timer_t tid_thr = 0;
    struct itimerspec its;
    struct timespec wait_ts = {2, 0};

    (void)sigemptyset(&tset);
    (void)sigaddset(&tset, SIGRTMIN + 3);
    (void)sigaddset(&tset, SIGRTMIN + 4);
    if (sigprocmask(SIG_BLOCK, &tset, &old_mask) != 0) return 30;

    memset(&sev, 0, sizeof(sev));
    sev.sigev_notify = SIGEV_SIGNAL;
    sev.sigev_signo = SIGRTMIN + 3;
    sev.sigev_value.sival_int = 777;
    if (timer_create(CLOCK_MONOTONIC, &sev, &tid_sig) != 0) return 31;
    its.it_value = (struct timespec){0, 10000000L};
    its.it_interval = (struct timespec){0, 0};
    if (timer_settime(tid_sig, 0, &its, NULL) != 0) return 32;
    if (sigtimedwait(&tset, &info, &wait_ts) != SIGRTMIN + 3
        || info.si_code != SI_TIMER || info.si_value.sival_int != 777) {
        (void)timer_delete(tid_sig);
        return 33;
    }
    if (timer_delete(tid_sig) != 0) return 34;

    /* 2. SIGEV_THREAD timer */
    memset(&sev, 0, sizeof(sev));
    sev.sigev_notify = SIGEV_THREAD;
    sev.sigev_value.sival_int = 888;
    sev.sigev_notify_function = timer_thread_cb;
    if (timer_create(CLOCK_MONOTONIC, &sev, &tid_thr) != 0) return 35;
    its.it_value = (struct timespec){0, 10000000L};
    its.it_interval = (struct timespec){0, 0};
    if (timer_settime(tid_thr, 0, &its, NULL) != 0) return 36;
    {
        struct timespec dl;

        (void)clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 2;
        (void)pthread_mutex_lock(&g_cb_lock);
        while (g_timer_cb_hits == 0) {
            if (pthread_cond_timedwait(&g_cb_cond, &g_cb_lock, &dl) == ETIMEDOUT) {
                break;
            }
        }
        (void)pthread_mutex_unlock(&g_cb_lock);
    }
    if (timer_delete(tid_thr) != 0) return 37;
    if (g_timer_cb_hits != 1 || g_timer_cb_val != 888) return 38;

    /* Rapid SIGEV_THREAD timer create -> arm -> delete -> recreate -> fire (slot-reuse safety) */
    {
        timer_t t_old = 0;
        timer_t t_new = 0;

        memset(&sev, 0, sizeof(sev));
        sev.sigev_notify = SIGEV_THREAD;
        sev.sigev_value.sival_int = 889;
        sev.sigev_notify_function = timer_thread_cb;
        if (timer_create(CLOCK_MONOTONIC, &sev, &t_old) != 0) return 381;
        its.it_value = (struct timespec){0, 50000000L};
        its.it_interval = (struct timespec){0, 0};
        if (timer_settime(t_old, 0, &its, NULL) != 0) return 382;
        if (timer_delete(t_old) != 0) return 383;

        sev.sigev_value.sival_int = 890;
        if (timer_create(CLOCK_MONOTONIC, &sev, &t_new) != 0) return 384;
        its.it_value = (struct timespec){0, 10000000L};
        if (timer_settime(t_new, 0, &its, NULL) != 0) return 385;
        struct timespec dl;

        (void)clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 2;
        (void)pthread_mutex_lock(&g_cb_lock);
        while (g_timer_cb_hits < 2) {
            if (pthread_cond_timedwait(&g_cb_cond, &g_cb_lock, &dl) == ETIMEDOUT) {
                break;
            }
        }
        (void)pthread_mutex_unlock(&g_cb_lock);
        if (timer_delete(t_new) != 0) return 386;
        if (g_timer_cb_hits != 2 || g_timer_cb_val != 890) return 387;
    }

    /* 3. mq_notify SIGEV_SIGNAL (SI_MESGQ + sival), SIGEV_THREAD, and multi-fd cancel */
    struct mq_attr attr = {.mq_flags = 0, .mq_maxmsg = 4, .mq_msgsize = 32};
    mqd_t mq = mq_open("/rtmq", O_RDWR | O_CREAT | O_EXCL, 0600, &attr);
    mqd_t mq2 = (mqd_t)-1;
    char msgbuf[32];

    if (mq == (mqd_t)-1) return 39;

    memset(&sev, 0, sizeof(sev));
    sev.sigev_notify = SIGEV_SIGNAL;
    sev.sigev_signo = SIGRTMIN + 4;
    sev.sigev_value.sival_int = 901;
    if (mq_notify(mq, &sev) != 0) return 40;
    if (mq_send(mq, "hi", 2, 1) != 0) return 41;
    if (sigtimedwait(&tset, &info, &wait_ts) != SIGRTMIN + 4
        || info.si_code != SI_MESGQ || info.si_value.sival_int != 901) {
        return 42;
    }
    if (mq_receive(mq, msgbuf, sizeof(msgbuf), NULL) != 2) return 43;

    memset(&sev, 0, sizeof(sev));
    sev.sigev_notify = SIGEV_THREAD;
    sev.sigev_value.sival_int = 902;
    sev.sigev_notify_function = mq_thread_cb;
    if (mq_notify(mq, &sev) != 0) return 44;
    if (mq_send(mq, "ok", 2, 2) != 0) return 45;
    {
        struct timespec dl;

        (void)clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 2;
        (void)pthread_mutex_lock(&g_cb_lock);
        while (g_mq_cb_hits == 0) {
            if (pthread_cond_timedwait(&g_cb_cond, &g_cb_lock, &dl) == ETIMEDOUT) {
                break;
            }
        }
        (void)pthread_mutex_unlock(&g_cb_lock);
    }
    if (mq_receive(mq, msgbuf, sizeof(msgbuf), NULL) != 2) return 46;
    if (g_mq_cb_hits != 1 || g_mq_cb_val != 902) return 48;

    /* Multi-descriptor cancel: register on mq, cancel via mq2, verify no spurious callback */
    mq2 = mq_open("/rtmq", O_RDWR);
    if (mq2 == (mqd_t)-1) return 481;
    sev.sigev_value.sival_int = 903;
    if (mq_notify(mq, &sev) != 0) return 482;
    if (mq_notify(mq2, NULL) != 0) return 483;
    if (mq_send(mq2, "no", 2, 1) != 0) return 484;
    {
        struct timespec brief = {0, 10000000L};

        (void)nanosleep(&brief, NULL);
    }
    if (mq_receive(mq, msgbuf, sizeof(msgbuf), NULL) != 2) return 485;
    if (g_mq_cb_hits != 1) return 486;
    if (mq_close(mq2) != 0 || mq_close(mq) != 0 || mq_unlink("/rtmq") != 0) return 47;

    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return 0;
}

static int check_robust_mutexes(void)
{
    pthread_mutexattr_t mattr;
    pthread_mutex_t rmutex;
    int rob = -1;
    pthread_t th;

    if (pthread_mutexattr_init(&mattr) != 0) return 50;
    if (pthread_mutexattr_getrobust(&mattr, &rob) != 0 || rob != PTHREAD_MUTEX_STALLED) return 51;
    if (pthread_mutexattr_setrobust(&mattr, PTHREAD_MUTEX_ROBUST) != 0) return 52;
    if (pthread_mutexattr_getrobust(&mattr, &rob) != 0 || rob != PTHREAD_MUTEX_ROBUST) return 53;
    if (pthread_mutex_init(&rmutex, &mattr) != 0) return 54;

    /* 1. In-process owner thread dies -> EOWNERDEAD -> consistent -> recover */
    if (pthread_create(&th, NULL, robust_abandon_worker, &rmutex) != 0) return 55;
    if (pthread_join(th, NULL) != 0) return 56;
    if (pthread_mutex_lock(&rmutex) != EOWNERDEAD) return 57;
    if (pthread_mutex_consistent(&rmutex) != 0) return 58;
    if (pthread_mutex_unlock(&rmutex) != 0) return 59;
    if (pthread_mutex_lock(&rmutex) != 0) return 60;
    if (pthread_mutex_unlock(&rmutex) != 0) return 61;

    /* 2. Owner dies -> unlock without consistent -> ENOTRECOVERABLE */
    if (pthread_create(&th, NULL, robust_abandon_worker, &rmutex) != 0) return 62;
    if (pthread_join(th, NULL) != 0) return 63;
    if (pthread_mutex_lock(&rmutex) != EOWNERDEAD) return 64;
    if (pthread_mutex_unlock(&rmutex) != 0) return 65;
    if (pthread_mutex_lock(&rmutex) != ENOTRECOVERABLE) return 66;
    if (pthread_mutex_destroy(&rmutex) != 0) return 67;

    /* 3. Cross-process PTHREAD_PROCESS_SHARED robust mutex owner exit -> EOWNERDEAD
     *    even while the dead owner is still an unreaped zombie (lock BEFORE waitpid)! */
    struct shared_rob_page {
        pthread_mutex_t mtx;
        volatile int child_locked;
    };
    int fd = shm_open("/rt_rob", O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return 68;
    if (ftruncate(fd, 4096) != 0) return 69;
    struct shared_rob_page *sh_p = (struct shared_rob_page *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0
    );
    (void)close(fd);
    if (sh_p == MAP_FAILED) return 70;
    sh_p->child_locked = 0;
    if (pthread_mutexattr_setpshared(&mattr, PTHREAD_PROCESS_SHARED) != 0) return 71;
    if (pthread_mutex_init(&sh_p->mtx, &mattr) != 0) return 72;

    pid_t pid = fork();
    if (pid < 0) return 73;
    if (pid == 0) {
        if (pthread_mutex_lock(&sh_p->mtx) != 0) {
            _exit(2);
        }
        __atomic_store_n(&sh_p->child_locked, 1, __ATOMIC_RELEASE);
        _exit(0);
    }
    while (__atomic_load_n(&sh_p->child_locked, __ATOMIC_ACQUIRE) == 0) {
        struct timespec brief = {0, 1000000L};

        (void)nanosleep(&brief, NULL);
    }
    /* Acquire BEFORE waitpid(): must detect unreaped zombie owner and return EOWNERDEAD! */
    if (pthread_mutex_lock(&sh_p->mtx) != EOWNERDEAD) return 76;
    if (pthread_mutex_consistent(&sh_p->mtx) != 0) return 77;
    if (pthread_mutex_unlock(&sh_p->mtx) != 0) return 78;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 74;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 75;
    if (pthread_mutex_destroy(&sh_p->mtx) != 0) return 79;
    (void)munmap(sh_p, 4096);
    if (shm_unlink("/rt_rob") != 0) return 80;
    (void)pthread_mutexattr_destroy(&mattr);
    return 0;
}

static int check_system_and_popen(void)
{
    int st;
    FILE *fp;
    char buf[64];

    if (system(NULL) == 0) return 85;
    st = system("exit 7");
    if (st < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 7) return 86;

    fp = popen("echo popen_read_ok", "r");
    if (fp == NULL) return 87;
    memset(buf, 0, sizeof(buf));
    if (fgets(buf, (int)sizeof(buf), fp) == NULL || strcmp(buf, "popen_read_ok\n") != 0) {
        (void)pclose(fp);
        return 88;
    }
    st = pclose(fp);
    if (st < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) return 89;

    fp = popen("read line && echo \"$line\" > /etc/rt_popen_tmp", "we");
    if (fp == NULL) return 90;
    if (fputs("popen_write_ok\n", fp) == EOF) {
        (void)pclose(fp);
        return 91;
    }
    st = pclose(fp);
    if (st < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) return 92;

    fp = fopen("/etc/rt_popen_tmp", "r");
    if (fp == NULL) return 93;
    memset(buf, 0, sizeof(buf));
    if (fgets(buf, (int)sizeof(buf), fp) == NULL || strcmp(buf, "popen_write_ok\n") != 0) {
        (void)fclose(fp);
        (void)unlink("/etc/rt_popen_tmp");
        return 94;
    }
    (void)fclose(fp);
    if (unlink("/etc/rt_popen_tmp") != 0) return 95;
    return 0;
}

static sigjmp_buf g_sj_sig_env;
static volatile sig_atomic_t g_sj_sig_count;
static sigjmp_buf g_sj_pth_env;
static volatile sig_atomic_t g_sj_pth_count;
static volatile uint64_t g_sj_sink;

static void sj_usr1_handler(int signo)
{
    if (signo == SIGUSR1) {
        g_sj_sig_count = g_sj_sig_count + 1;
        siglongjmp(g_sj_sig_env, 100 + (int)g_sj_sig_count);
    }
}

static void sj_usr2_pth_handler(int signo)
{
    if (signo == SIGUSR2) {
        g_sj_pth_count = g_sj_pth_count + 1;
        siglongjmp(g_sj_pth_env, 200 + (int)g_sj_pth_count);
    }
}

static __attribute__((noinline)) uint64_t sj_touch_value(uint64_t x)
{
    g_sj_sink = x;
    return x;
}

static __attribute__((noinline)) void sj_nested_jump(jmp_buf env, int depth, int val)
{
    /* Clobber all 12 callee-saved registers across a noinline call before longjmp. */
    uint64_t c0 = sj_touch_value((uint64_t)depth + 1U);
    uint64_t c1 = sj_touch_value(c0 + 3U);
    uint64_t c2 = sj_touch_value(c1 + 5U);
    uint64_t c3 = sj_touch_value(c2 + 7U);
    uint64_t c4 = sj_touch_value(c3 + 11U);
    uint64_t c5 = sj_touch_value(c4 + 13U);
    uint64_t c6 = sj_touch_value(c5 + 17U);
    uint64_t c7 = sj_touch_value(c6 + 19U);
    uint64_t c8 = sj_touch_value(c7 + 23U);
    uint64_t c9 = sj_touch_value(c8 + 29U);
    uint64_t c10 = sj_touch_value(c9 + 31U);
    uint64_t c11 = sj_touch_value(c10 + 37U);

    g_sj_sink = c0 ^ c1 ^ c2 ^ c3 ^ c4 ^ c5 ^ c6 ^ c7 ^ c8 ^ c9 ^ c10 ^ c11;
    if (depth > 0) {
        sj_nested_jump(env, depth - 1, val);
    }
    longjmp(env, val);
}

static __attribute__((noinline)) int sj_check_callee_saved_regs(void)
{
    jmp_buf jb;
    uint64_t r0 = sj_touch_value(UINT64_C(0x11110001));
    uint64_t r1 = sj_touch_value(UINT64_C(0x11110002));
    uint64_t r2 = sj_touch_value(UINT64_C(0x11110003));
    uint64_t r3 = sj_touch_value(UINT64_C(0x11110004));
    uint64_t r4 = sj_touch_value(UINT64_C(0x11110005));
    uint64_t r5 = sj_touch_value(UINT64_C(0x11110006));
    uint64_t r6 = sj_touch_value(UINT64_C(0x11110007));
    uint64_t r7 = sj_touch_value(UINT64_C(0x11110008));
    uint64_t r8 = sj_touch_value(UINT64_C(0x11110009));
    uint64_t r9 = sj_touch_value(UINT64_C(0x1111000a));
    uint64_t r10 = sj_touch_value(UINT64_C(0x1111000b));
    uint64_t r11 = sj_touch_value(UINT64_C(0x1111000c));

    if (setjmp(jb) == 0) {
        sj_nested_jump(jb, 1, 99);
    }
    if (r0 != UINT64_C(0x11110001) || r1 != UINT64_C(0x11110002)
        || r2 != UINT64_C(0x11110003) || r3 != UINT64_C(0x11110004)
        || r4 != UINT64_C(0x11110005) || r5 != UINT64_C(0x11110006)
        || r6 != UINT64_C(0x11110007) || r7 != UINT64_C(0x11110008)
        || r8 != UINT64_C(0x11110009) || r9 != UINT64_C(0x1111000a)
        || r10 != UINT64_C(0x1111000b) || r11 != UINT64_C(0x1111000c)) {
        return 1;
    }
    return 0;
}

static void *sj_pthread_fn(void *arg)
{
    sigset_t m;
    sigset_t cur;
    struct sigaction sa;
    struct sigaction old_sa;

    (void)arg;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR2);
    if (pthread_sigmask(SIG_UNBLOCK, &m, NULL) != 0) {
        return (void *)(uintptr_t)1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sj_usr2_pth_handler;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGUSR2, &sa, &old_sa) != 0) {
        return (void *)(uintptr_t)2;
    }
    g_sj_pth_count = 0;
    /* Jump out of a pthread_kill()-delivered signal handler twice, proving mask restoration. */
    for (int iter = 1; iter <= 2; ++iter) {
        int rc = sigsetjmp(g_sj_pth_env, 1);

        if (rc == 0) {
            if (pthread_kill(pthread_self(), SIGUSR2) != 0) {
                (void)sigaction(SIGUSR2, &old_sa, NULL);
                return (void *)(uintptr_t)3;
            }
            (void)sigaction(SIGUSR2, &old_sa, NULL);
            return (void *)(uintptr_t)4;
        }
        if (rc != 200 + iter || g_sj_pth_count != iter) {
            (void)sigaction(SIGUSR2, &old_sa, NULL);
            return (void *)(uintptr_t)5;
        }
        sigemptyset(&cur);
        if (pthread_sigmask(SIG_SETMASK, NULL, &cur) != 0 || sigismember(&cur, SIGUSR2) != 0) {
            (void)sigaction(SIGUSR2, &old_sa, NULL);
            return (void *)(uintptr_t)6;
        }
    }
    if (sigaction(SIGUSR2, &old_sa, NULL) != 0) {
        return (void *)(uintptr_t)7;
    }
    return NULL;
}

static int check_setjmp_and_sigsetjmp(void)
{
    jmp_buf jb;
    sigjmp_buf sjb;
    volatile int step = 0;
    volatile int rc;
    sigset_t mask;
    sigset_t cur;
    struct sigaction sa;
    struct sigaction old_sa;
    pthread_t th;
    void *tret = NULL;

#ifndef setjmp
    return 100;
#endif
    /* 1. Basic setjmp/longjmp across nested frames: val==0 maps to 1, neg & pos preserved. */
    rc = setjmp(jb);
    if (rc == 0) {
        step = 1;
        sj_nested_jump(jb, 3, 0);
    }
    if (step == 1) {
        if (rc != 1) return 101;
        step = 2;
        sj_nested_jump(jb, 2, -17);
    }
    if (step == 2) {
        if (rc != -17) return 102;
        step = 3;
        sj_nested_jump(jb, 1, 42);
    }
    if (step != 3 || rc != 42) return 103;
    if (sj_check_callee_saved_regs() != 0) return 103;

    /* 2. sigsetjmp(sjb, 1) restores signal mask; sigsetjmp(sjb, 0) does NOT restore mask. */
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR2);
    if (sigprocmask(SIG_UNBLOCK, &mask, NULL) != 0) return 104;
    rc = sigsetjmp(sjb, 1);
    if (rc == 0) {
        if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) return 105;
        errno = ENOENT;
        siglongjmp(sjb, 77);
    }
    if (rc != 77 || errno != ENOENT) return 106;
    if (sigprocmask(SIG_SETMASK, NULL, &cur) != 0 || sigismember(&cur, SIGUSR2) != 0) return 107;

    rc = sigsetjmp(sjb, 0);
    if (rc == 0) {
        if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) return 108;
        siglongjmp(sjb, 0);
    }
    if (rc != 1) return 109;
    if (sigprocmask(SIG_SETMASK, NULL, &cur) != 0 || sigismember(&cur, SIGUSR2) != 1) return 110;
    if (sigprocmask(SIG_UNBLOCK, &mask, NULL) != 0) return 111;

    /* 3. siglongjmp OUT of a kernel-delivered signal handler TWICE proves SIGUSR1 unblocked! */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sj_usr1_handler;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGUSR1, &sa, &old_sa) != 0) return 112;
    g_sj_sig_count = 0;
    for (int iter = 1; iter <= 2; ++iter) {
        rc = sigsetjmp(g_sj_sig_env, 1);
        if (rc == 0) {
            if (kill(getpid(), SIGUSR1) != 0) return 113;
            return 114;
        }
        if (rc != 100 + iter || g_sj_sig_count != iter) return 115;
        if (sigprocmask(SIG_SETMASK, NULL, &cur) != 0 || sigismember(&cur, SIGUSR1) != 0) {
            return 116;
        }
    }
    if (sigaction(SIGUSR1, &old_sa, NULL) != 0) return 117;

    /* 4. sigsetjmp/siglongjmp inside a POSIX thread restores per-thread signal mask. */
    if (pthread_create(&th, NULL, sj_pthread_fn, NULL) != 0) return 118;
    if (pthread_join(th, &tret) != 0 || tret != NULL) return 119;
    return 0;
}

static int check_wordexp(void)
{
    wordexp_t we;
    int fd1;
    int fd2;
    int rc;

    if (setenv("HOME", "/etc", 1) != 0 || setenv("WVAR", "hello_world", 1) != 0) {
        return 120;
    }
    /* Create 2 temp files to verify real RAMFS pathname globbing via wordexp(). */
    fd1 = open("/etc/wx_a.wex", O_WRONLY | O_CREAT | O_EXCL, 0644);
    fd2 = open("/etc/wx_b.wex", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd1 < 0 || fd2 < 0) return 121;
    (void)close(fd1);
    (void)close(fd2);

    /* 1. Tilde + parameter + trim + arith + real $(...) (suppressing stderr!) & backtick + glob. */
    rc = wordexp(
        "~/sub ${WVAR#hello_} $((6 * 7)) $(cd /no_such_dir; echo cmd_a cmd_b) `echo bt_ok` /etc/wx_*.wex '/etc/wx_*.wex'",
        &we, 0
    );
    (void)unlink("/etc/wx_a.wex");
    (void)unlink("/etc/wx_b.wex");
    if (rc != 0 || we.we_wordc != 9U
        || strcmp(we.we_wordv[0], "/etc/sub") != 0
        || strcmp(we.we_wordv[1], "world") != 0
        || strcmp(we.we_wordv[2], "42") != 0
        || strcmp(we.we_wordv[3], "cmd_a") != 0
        || strcmp(we.we_wordv[4], "cmd_b") != 0
        || strcmp(we.we_wordv[5], "bt_ok") != 0
        || strcmp(we.we_wordv[6], "/etc/wx_a.wex") != 0
        || strcmp(we.we_wordv[7], "/etc/wx_b.wex") != 0
        || strcmp(we.we_wordv[8], "/etc/wx_*.wex") != 0
        || we.we_wordv[9] != NULL) {
        fprintf(stderr, "wordexp rc=%d wordc=%zu\n", rc, we.we_wordc);
        for (size_t i = 0; rc == 0 && i < we.we_wordc; ++i) {
            fprintf(stderr, "  [%zu]=<%s>\n", i, we.we_wordv[i]);
        }
        wordfree(&we);
        return 128;
    }
    wordfree(&we);

    /* Re-verify exact count + WRDE_DOOFFS + WRDE_APPEND + WRDE_REUSE + error flags. */
    we.we_offs = 1U;
    rc = wordexp("~/sub ${WVAR#hello_} $((6 * 7))", &we, WRDE_DOOFFS);
    if (rc != 0 || we.we_wordc != 3U || we.we_wordv[0] != NULL
        || strcmp(we.we_wordv[1], "/etc/sub") != 0
        || strcmp(we.we_wordv[2], "world") != 0
        || strcmp(we.we_wordv[3], "42") != 0 || we.we_wordv[4] != NULL) {
        wordfree(&we);
        return 122;
    }
    we.we_wordv[0] = "argv0";
    if (wordexp("$(echo blocked)", &we, WRDE_DOOFFS | WRDE_APPEND | WRDE_NOCMD) != WRDE_CMDSUB) {
        wordfree(&we);
        return 123;
    }
    if (wordexp("$NO_SUCH_VAR", &we, WRDE_DOOFFS | WRDE_APPEND | WRDE_UNDEF) != WRDE_BADVAL) {
        wordfree(&we);
        return 124;
    }
    if (wordexp("bad | pipe", &we, WRDE_DOOFFS | WRDE_APPEND) != WRDE_BADCHAR) {
        wordfree(&we);
        return 125;
    }
    if (wordexp("'appended word'", &we, WRDE_DOOFFS | WRDE_APPEND) != 0
        || we.we_wordc != 4U || strcmp(we.we_wordv[0], "argv0") != 0
        || strcmp(we.we_wordv[4], "appended word") != 0) {
        wordfree(&we);
        return 126;
    }
    if (wordexp("reused", &we, WRDE_REUSE) != 0
        || we.we_wordc != 1U || strcmp(we.we_wordv[0], "reused") != 0 || we.we_wordv[1] != NULL) {
        wordfree(&we);
        return 127;
    }
    wordfree(&we);
    return 0;
}

int main(void)
{
    int rc;

    rc = check_rt_signals();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_sigev_timers_and_mq();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_robust_mutexes();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_system_and_popen();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_setjmp_and_sigsetjmp();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_wordexp();
    if (rc != 0) {
        fprintf(stderr, "rt_signals_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    printf("MICROS_POSIX_RT_SIGNALS_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
