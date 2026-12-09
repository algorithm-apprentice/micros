#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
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
    printf("MICROS_POSIX_RT_SIGNALS_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
