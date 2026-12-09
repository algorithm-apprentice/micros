#define _POSIX_C_SOURCE 200809L
#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_cb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cb_cond = PTHREAD_COND_INITIALIZER;
static int g_aio_cb_hits;
static int g_aio_cb_val;
static int g_aio_cb_usr1_blocked;
static int g_lio_cb_hits;
static int g_lio_cb_val;
static struct aiocb g_sighandler_cb;
static volatile sig_atomic_t g_sighandler_done;
static volatile sig_atomic_t g_sighandler_err;
static volatile sig_atomic_t g_sighandler_ret;

static void aio_siginfo_reaper(int signo, siginfo_t *info, void *ucontext)
{
    (void)signo;
    (void)ucontext;
    if (info != NULL && info->si_code == SI_ASYNCIO && info->si_value.sival_int == 799) {
        /* Async-signal-safe calls to aio_error() and aio_return() from signal handler! */
        g_sighandler_err = aio_error(&g_sighandler_cb);
        g_sighandler_ret = (sig_atomic_t)aio_return(&g_sighandler_cb);
        g_sighandler_done = 1;
    }
}

static void aio_thread_cb(union sigval sv)
{
    sigset_t cur_mask;

    (void)sigemptyset(&cur_mask);
    (void)pthread_sigmask(SIG_SETMASK, NULL, &cur_mask);
    (void)pthread_mutex_lock(&g_cb_lock);
    g_aio_cb_val = sv.sival_int;
    g_aio_cb_usr1_blocked = sigismember(&cur_mask, SIGUSR1);
    ++g_aio_cb_hits;
    (void)pthread_cond_broadcast(&g_cb_cond);
    (void)pthread_mutex_unlock(&g_cb_lock);
}

static void lio_thread_cb(union sigval sv)
{
    (void)pthread_mutex_lock(&g_cb_lock);
    g_lio_cb_val = sv.sival_int;
    ++g_lio_cb_hits;
    (void)pthread_cond_broadcast(&g_cb_cond);
    (void)pthread_mutex_unlock(&g_cb_lock);
}

static int wait_cb_counter(const int *counter, int target)
{
    struct timespec dl;

    (void)clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;
    (void)pthread_mutex_lock(&g_cb_lock);
    while (*counter < target) {
        if (pthread_cond_timedwait(&g_cb_cond, &g_cb_lock, &dl) == ETIMEDOUT) {
            (void)pthread_mutex_unlock(&g_cb_lock);
            return -1;
        }
    }
    (void)pthread_mutex_unlock(&g_cb_lock);
    return 0;
}

static int check_regular_file_and_notifications(void)
{
    sigset_t set;
    sigset_t old_mask;
    siginfo_t info;
    struct timespec wait_ts = {2, 0};

    if (_POSIX_ASYNCHRONOUS_IO != 202405L) return 1;
    if (sysconf(_SC_ASYNCHRONOUS_IO) != 202405L) return 2;
    if (sysconf(_SC_AIO_MAX) < _POSIX_AIO_MAX) return 3;
    if (sysconf(_SC_AIO_LISTIO_MAX) < _POSIX_AIO_LISTIO_MAX) return 4;
    if (sysconf(_SC_AIO_PRIO_DELTA_MAX) != 0) return 5;

    (void)sigemptyset(&set);
    (void)sigaddset(&set, SIGRTMIN);
    (void)sigaddset(&set, SIGRTMIN + 1);
    if (sigprocmask(SIG_BLOCK, &set, &old_mask) != 0) return 6;

    int fd = open("/etc/aio_test_1", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return 7;
    if (write(fd, "0123456789ABCDEF", 16) != 16) return 8;
    if (lseek(fd, 4, SEEK_SET) != 4) return 9;

    /* 1. aio_write at offset 8 with SIGEV_SIGNAL (SI_ASYNCIO) must leave FD offset == 4 */
    static struct aiocb wcb;
    const char *patch = "WXYZ";

    memset(&wcb, 0, sizeof(wcb));
    wcb.aio_fildes = fd;
    wcb.aio_offset = 8;
    wcb.aio_buf = (void *)(uintptr_t)patch;
    wcb.aio_nbytes = 4;
    wcb.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
    wcb.aio_sigevent.sigev_signo = SIGRTMIN;
    wcb.aio_sigevent.sigev_value.sival_int = 701;
    if (aio_write(&wcb) != 0) return 10;

    const struct aiocb *wlist[1] = {&wcb};
    if (aio_suspend(wlist, 1, &wait_ts) != 0) return 11;
    if (aio_error(&wcb) != 0) return 12;
    if (aio_return(&wcb) != 4) return 13;
    /* Second aio_return must fail with EINVAL */
    errno = 0;
    if (aio_return(&wcb) != -1 || errno != EINVAL) return 14;
    if (lseek(fd, 0, SEEK_CUR) != 4) return 15;
    if (sigtimedwait(&set, &info, &wait_ts) != SIGRTMIN
        || info.si_code != SI_ASYNCIO || info.si_value.sival_int != 701) {
        return 16;
    }

    /* 2. aio_fsync(O_SYNC) with SIGEV_THREAD and nonzero aio_reqprio (ignored per POSIX) */
    static struct aiocb fcb;

    memset(&fcb, 0, sizeof(fcb));
    fcb.aio_fildes = fd;
    fcb.aio_reqprio = 99;
    fcb.aio_sigevent.sigev_notify = SIGEV_THREAD;
    fcb.aio_sigevent.sigev_value.sival_int = 702;
    fcb.aio_sigevent.sigev_notify_function = aio_thread_cb;
    if (aio_fsync(O_SYNC, &fcb) != 0) return 17;
    const struct aiocb *flist[1] = {&fcb};
    if (aio_suspend(flist, 1, &wait_ts) != 0) return 18;
    if (aio_error(&fcb) != 0 || aio_return(&fcb) != 0) return 19;
    if (wait_cb_counter(&g_aio_cb_hits, 1) != 0 || g_aio_cb_val != 702
        || g_aio_cb_usr1_blocked != 0) {
        return 20;
    }

    /* 2b. Async-signal-safe aio_error() + aio_return() inside SA_SIGINFO handler */
    {
        struct sigaction sa;
        char sbuf[4];

        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = aio_siginfo_reaper;
        sa.sa_flags = SA_SIGINFO;
        (void)sigemptyset(&sa.sa_mask);
        if (sigaction(SIGRTMIN + 3, &sa, NULL) != 0) return 201;
        g_sighandler_done = 0;
        g_sighandler_err = -1;
        g_sighandler_ret = -1;
        memset(&g_sighandler_cb, 0, sizeof(g_sighandler_cb));
        g_sighandler_cb.aio_fildes = fd;
        g_sighandler_cb.aio_offset = 0;
        g_sighandler_cb.aio_buf = sbuf;
        g_sighandler_cb.aio_nbytes = 4;
        g_sighandler_cb.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
        g_sighandler_cb.aio_sigevent.sigev_signo = SIGRTMIN + 3;
        g_sighandler_cb.aio_sigevent.sigev_value.sival_int = 799;
        if (aio_read(&g_sighandler_cb) != 0) return 202;
        for (int tries = 0; g_sighandler_done == 0 && tries < 200; ++tries) {
            struct timespec brief = {0, 5000000L};

            (void)nanosleep(&brief, NULL);
        }
        if (g_sighandler_done != 1 || g_sighandler_err != 0 || g_sighandler_ret != 4) {
            return 203;
        }
        sa.sa_handler = SIG_DFL;
        sa.sa_flags = 0;
        (void)sigaction(SIGRTMIN + 3, &sa, NULL);
    }

    /* 3. aio_read verifying patched bytes and unchanged FD offset */
    static struct aiocb rcb;
    char rbuf[20];

    memset(rbuf, 0, sizeof(rbuf));
    memset(&rcb, 0, sizeof(rcb));
    rcb.aio_fildes = fd;
    rcb.aio_offset = 0;
    rcb.aio_buf = rbuf;
    rcb.aio_nbytes = 16;
    rcb.aio_sigevent.sigev_notify = SIGEV_NONE;
    if (aio_read(&rcb) != 0) return 21;
    const struct aiocb *rlist[1] = {&rcb};
    if (aio_suspend(rlist, 1, &wait_ts) != 0) return 22;
    if (aio_error(&rcb) != 0 || aio_return(&rcb) != 16) return 23;
    if (memcmp(rbuf, "01234567WXYZCDEF", 16) != 0) return 24;
    if (lseek(fd, 0, SEEK_CUR) != 4) return 25;

    /* 4. Multi-chunk (> 4096 B) regular file aio_write + aio_read */
    static uint8_t big_w[5000];
    static uint8_t big_r[5000];

    for (size_t i = 0; i < sizeof(big_w); ++i) {
        big_w[i] = (uint8_t)((i * 131U + 17U) & 0xffU);
    }
    memset(big_r, 0, sizeof(big_r));
    memset(&wcb, 0, sizeof(wcb));
    wcb.aio_fildes = fd;
    wcb.aio_offset = 0;
    wcb.aio_buf = big_w;
    wcb.aio_nbytes = sizeof(big_w);
    if (aio_write(&wcb) != 0) return 26;
    if (aio_suspend(wlist, 1, &wait_ts) != 0) return 27;
    if (aio_error(&wcb) != 0 || aio_return(&wcb) != (ssize_t)sizeof(big_w)) return 28;

    memset(&rcb, 0, sizeof(rcb));
    rcb.aio_fildes = fd;
    rcb.aio_offset = 0;
    rcb.aio_buf = big_r;
    rcb.aio_nbytes = sizeof(big_r);
    if (aio_read(&rcb) != 0) return 29;
    if (aio_suspend(rlist, 1, &wait_ts) != 0) return 30;
    if (aio_error(&rcb) != 0 || aio_return(&rcb) != (ssize_t)sizeof(big_r)) return 31;
    if (memcmp(big_w, big_r, sizeof(big_w)) != 0) return 32;
    (void)close(fd);

    /* 5. O_APPEND aio_write ignores aio_offset */
    int afd = open("/etc/aio_test_2", O_RDWR | O_CREAT | O_TRUNC | O_APPEND, 0600);
    if (afd < 0) return 33;
    if (write(afd, "HEAD", 4) != 4) return 34;
    memset(&wcb, 0, sizeof(wcb));
    wcb.aio_fildes = afd;
    wcb.aio_offset = 0; /* Must be ignored due to O_APPEND */
    wcb.aio_buf = (void *)(uintptr_t)"TAIL";
    wcb.aio_nbytes = 4;
    if (aio_write(&wcb) != 0) return 35;
    if (aio_suspend(wlist, 1, &wait_ts) != 0) return 36;
    if (aio_error(&wcb) != 0 || aio_return(&wcb) != 4) return 37;
    memset(rbuf, 0, sizeof(rbuf));
    if (pread(afd, rbuf, 8, 0) != 8 || memcmp(rbuf, "HEADTAIL", 8) != 0) return 38;
    (void)close(afd);

    /* 6. Error validation checks */
    int ro_fd = open("/etc/aio_test_2", O_RDONLY);
    if (ro_fd < 0) return 39;
    memset(&wcb, 0, sizeof(wcb));
    wcb.aio_fildes = ro_fd;
    wcb.aio_buf = rbuf;
    wcb.aio_nbytes = 4;
    errno = 0;
    if (aio_write(&wcb) != -1 || errno != EBADF) return 40;
    errno = 0;
    if (aio_fsync(O_SYNC, &wcb) != -1 || errno != EBADF) return 41;
    errno = 0;
    if (aio_fsync(0, &wcb) != -1 || errno != EINVAL) return 42;
    wcb.aio_reqprio = 1;
    errno = 0;
    if (aio_read(&wcb) != -1 || errno != EINVAL) return 43;
    errno = 0;
    if (aio_cancel(999, NULL) != -1 || errno != EBADF) return 44;
    (void)close(ro_fd);

    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return 0;
}

static int check_cancel_and_concurrent_pipe(void)
{
    sigset_t set;
    sigset_t old_mask;
    siginfo_t info;
    struct timespec wait_ts = {2, 0};

    (void)sigemptyset(&set);
    (void)sigaddset(&set, SIGRTMIN + 1);
    if (sigprocmask(SIG_BLOCK, &set, &old_mask) != 0) return 50;

    /* 1. AIO_CANCELED on queued regular-file request + SI_ASYNCIO notification */
    int fd = open("/etc/aio_test_2", O_RDWR);
    if (fd < 0) return 51;
    struct aiocb ccb;
    char cbuf[8] = "cancel!";

    memset(&ccb, 0, sizeof(ccb));
    ccb.aio_fildes = fd;
    ccb.aio_offset = 0;
    ccb.aio_buf = cbuf;
    ccb.aio_nbytes = 7;
    ccb.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
    ccb.aio_sigevent.sigev_signo = SIGRTMIN + 1;
    ccb.aio_sigevent.sigev_value.sival_int = 703;
    if (aio_write(&ccb) != 0) return 52;
    /* Before yielding, request is still QUEUED -> must return AIO_CANCELED */
    if (aio_cancel(fd, &ccb) != AIO_CANCELED) return 53;
    if (aio_error(&ccb) != ECANCELED) return 54;
    errno = 0;
    if (aio_return(&ccb) != -1 || errno != ECANCELED) return 55;
    if (sigtimedwait(&set, &info, &wait_ts) != SIGRTMIN + 1
        || info.si_code != SI_ASYNCIO || info.si_value.sival_int != 703) {
        return 56;
    }
    if (aio_cancel(fd, &ccb) != AIO_ALLDONE) return 57;
    (void)close(fd);

    /* 2. Concurrent pipe aio_read (IN_PROGRESS -> AIO_NOTCANCELED + aio_suspend EAGAIN)
     *    unblocked by pipe aio_write on the second worker -> completes cleanly! */
    int pfd[2];
    if (pipe(pfd) != 0) return 58;
    struct aiocb pr;
    struct aiocb pw;
    char pbuf[16];

    memset(pbuf, 0, sizeof(pbuf));
    memset(&pr, 0, sizeof(pr));
    pr.aio_fildes = pfd[0];
    pr.aio_buf = pbuf;
    pr.aio_nbytes = 8;
    if (aio_read(&pr) != 0) return 59;
    /* Let worker 1 dequeue and block on empty pipe read */
    struct timespec brief = {0, 5000000L};
    (void)nanosleep(&brief, NULL);
    if (aio_cancel(pfd[0], &pr) != AIO_NOTCANCELED) return 60;
    /* aio_suspend with short timeout must return -1 with errno == EAGAIN */
    const struct aiocb *plist[1] = {&pr};
    errno = 0;
    if (aio_suspend(plist, 1, &brief) != -1 || errno != EAGAIN) return 61;

    /* Submit aio_write on pipe[1] -> executes on second worker and wakes pr! */
    memset(&pw, 0, sizeof(pw));
    pw.aio_fildes = pfd[1];
    pw.aio_buf = (void *)(uintptr_t)"PIPEAIO!";
    pw.aio_nbytes = 8;
    if (aio_write(&pw) != 0) return 62;

    if (aio_suspend(plist, 1, &wait_ts) != 0) return 63;
    const struct aiocb *pwlist[1] = {&pw};
    if (aio_suspend(pwlist, 1, &wait_ts) != 0) return 64;
    if (aio_error(&pr) != 0 || aio_return(&pr) != 8) return 65;
    if (aio_error(&pw) != 0 || aio_return(&pw) != 8) return 66;
    if (memcmp(pbuf, "PIPEAIO!", 8) != 0) return 67;
    if (aio_cancel(pfd[0], &pr) != AIO_ALLDONE) return 68;

    /* 3. Back-to-back lio_listio(LIO_WAIT) concurrent pipe read + write while a worker is
     *    parked idle: must spawn worker 2 and complete without deadlocking! */
    memset(pbuf, 0, sizeof(pbuf));
    memset(&pr, 0, sizeof(pr));
    memset(&pw, 0, sizeof(pw));
    pr.aio_fildes = pfd[0];
    pr.aio_buf = pbuf;
    pr.aio_nbytes = 6;
    pr.aio_lio_opcode = LIO_READ;
    pw.aio_fildes = pfd[1];
    pw.aio_buf = (void *)(uintptr_t)"LIOPW!";
    pw.aio_nbytes = 6;
    pw.aio_lio_opcode = LIO_WRITE;
    struct aiocb *b2b[2] = {&pr, &pw};
    if (lio_listio(LIO_WAIT, b2b, 2, NULL) != 0) return 681;
    if (aio_error(&pr) != 0 || aio_return(&pr) != 6) return 682;
    if (aio_error(&pw) != 0 || aio_return(&pw) != 6) return 683;
    if (memcmp(pbuf, "LIOPW!", 6) != 0) return 684;

    (void)close(pfd[0]);
    (void)close(pfd[1]);

    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return 0;
}

static int check_lio_listio_and_fork(void)
{
    sigset_t set;
    sigset_t old_mask;
    siginfo_t info;
    struct timespec wait_ts = {2, 0};

    (void)sigemptyset(&set);
    (void)sigaddset(&set, SIGRTMIN + 2);
    if (sigprocmask(SIG_BLOCK, &set, &old_mask) != 0) return 70;

    int fd = open("/etc/aio_test_1", O_RDWR | O_TRUNC);
    if (fd < 0) return 71;

    /* 1. LIO_WAIT with two LIO_WRITE entries, a LIO_NOP, and a NULL slot */
    static struct aiocb c0;
    static struct aiocb c1;
    static struct aiocb cnop;

    memset(&c0, 0, sizeof(c0));
    memset(&c1, 0, sizeof(c1));
    memset(&cnop, 0, sizeof(cnop));
    c0.aio_fildes = fd;
    c0.aio_offset = 0;
    c0.aio_buf = (void *)(uintptr_t)"ALPHA___";
    c0.aio_nbytes = 8;
    c0.aio_lio_opcode = LIO_WRITE;

    c1.aio_fildes = fd;
    c1.aio_offset = 8;
    c1.aio_buf = (void *)(uintptr_t)"OMEGA___";
    c1.aio_nbytes = 8;
    c1.aio_lio_opcode = LIO_WRITE;

    cnop.aio_lio_opcode = LIO_NOP;

    struct aiocb *wlist[4] = {&c0, NULL, &cnop, &c1};
    if (lio_listio(LIO_WAIT, wlist, 4, NULL) != 0) return 72;
    if (aio_error(&c0) != 0 || aio_return(&c0) != 8) return 73;
    if (aio_error(&c1) != 0 || aio_return(&c1) != 8) return 74;

    /* 2. LIO_NOWAIT with SIGEV_SIGNAL (SI_ASYNCIO) batch notification */
    char b0[8];
    char b1[8];
    struct sigevent lsev;

    memset(b0, 0, sizeof(b0));
    memset(b1, 0, sizeof(b1));
    memset(&c0, 0, sizeof(c0));
    memset(&c1, 0, sizeof(c1));
    c0.aio_fildes = fd;
    c0.aio_offset = 0;
    c0.aio_buf = b0;
    c0.aio_nbytes = 8;
    c0.aio_lio_opcode = LIO_READ;

    c1.aio_fildes = fd;
    c1.aio_offset = 8;
    c1.aio_buf = b1;
    c1.aio_nbytes = 8;
    c1.aio_lio_opcode = LIO_READ;

    memset(&lsev, 0, sizeof(lsev));
    lsev.sigev_notify = SIGEV_SIGNAL;
    lsev.sigev_signo = SIGRTMIN + 2;
    lsev.sigev_value.sival_int = 704;

    struct aiocb *rlist[2] = {&c0, &c1};
    if (lio_listio(LIO_NOWAIT, rlist, 2, &lsev) != 0) return 75;
    if (sigtimedwait(&set, &info, &wait_ts) != SIGRTMIN + 2
        || info.si_code != SI_ASYNCIO || info.si_value.sival_int != 704) {
        return 76;
    }
    if (aio_error(&c0) != 0 || aio_return(&c0) != 8) return 77;
    if (aio_error(&c1) != 0 || aio_return(&c1) != 8) return 78;
    if (memcmp(b0, "ALPHA___", 8) != 0 || memcmp(b1, "OMEGA___", 8) != 0) return 79;

    /* 3. LIO_NOWAIT with SIGEV_THREAD batch notification */
    memset(&c0, 0, sizeof(c0));
    c0.aio_fildes = fd;
    c0.aio_offset = 0;
    c0.aio_buf = b0;
    c0.aio_nbytes = 8;
    c0.aio_lio_opcode = LIO_READ;
    memset(&lsev, 0, sizeof(lsev));
    lsev.sigev_notify = SIGEV_THREAD;
    lsev.sigev_value.sival_int = 705;
    lsev.sigev_notify_function = lio_thread_cb;
    struct aiocb *tlist[1] = {&c0};
    if (lio_listio(LIO_NOWAIT, tlist, 1, &lsev) != 0) return 80;
    if (wait_cb_counter(&g_lio_cb_hits, 1) != 0 || g_lio_cb_val != 705) return 81;
    if (aio_error(&c0) != 0 || aio_return(&c0) != 8) return 82;

    /* 4. LIO_WAIT partial failure: bad fd returns -1/EIO while valid entry completes */
    static struct aiocb bad;

    memset(&bad, 0, sizeof(bad));
    bad.aio_fildes = 999;
    bad.aio_buf = b1;
    bad.aio_nbytes = 4;
    bad.aio_lio_opcode = LIO_READ;
    memset(&c0, 0, sizeof(c0));
    c0.aio_fildes = fd;
    c0.aio_offset = 0;
    c0.aio_buf = b0;
    c0.aio_nbytes = 8;
    c0.aio_lio_opcode = LIO_READ;
    struct aiocb *mlist[2] = {&bad, &c0};
    errno = 0;
    if (lio_listio(LIO_WAIT, mlist, 2, NULL) != -1 || errno != EIO) return 83;
    if (aio_error(&bad) != EBADF) return 84;
    errno = 0;
    if (aio_return(&bad) != -1 || errno != EBADF) return 85;
    if (aio_error(&c0) != 0 || aio_return(&c0) != 8) return 86;

    /* 4b. Duplicate cb_ptr in lio_listio must NOT clobber the live in-flight aiocb! */
    memset(b0, 0, sizeof(b0));
    memset(&c0, 0, sizeof(c0));
    c0.aio_fildes = fd;
    c0.aio_offset = 0;
    c0.aio_buf = b0;
    c0.aio_nbytes = 8;
    c0.aio_lio_opcode = LIO_READ;
    struct aiocb *duplist[2] = {&c0, &c0};
    errno = 0;
    if (lio_listio(LIO_WAIT, duplist, 2, NULL) != -1 || errno != EIO) return 861;
    if (aio_error(&c0) != 0 || aio_return(&c0) != 8) return 862;
    if (memcmp(b0, "ALPHA___", 8) != 0) return 863;

    /* 5. fork() child uses AIO cleanly after parent AIO activity */
    pid_t pid = fork();
    if (pid < 0) return 87;
    if (pid == 0) {
        struct aiocb kcb;
        char kbuf[8];

        memset(kbuf, 0, sizeof(kbuf));
        memset(&kcb, 0, sizeof(kcb));
        kcb.aio_fildes = fd;
        kcb.aio_offset = 8;
        kcb.aio_buf = kbuf;
        kcb.aio_nbytes = 8;
        if (aio_read(&kcb) != 0) _exit(2);
        const struct aiocb *klist[1] = {&kcb};
        if (aio_suspend(klist, 1, &wait_ts) != 0) _exit(3);
        if (aio_error(&kcb) != 0 || aio_return(&kcb) != 8) _exit(4);
        if (memcmp(kbuf, "OMEGA___", 8) != 0) _exit(5);
        _exit(0);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 88;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 89;

    (void)close(fd);
    if (unlink("/etc/aio_test_1") != 0) return 90;
    if (unlink("/etc/aio_test_2") != 0) return 91;
    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return 0;
}

int main(void)
{
    int rc;

    rc = check_regular_file_and_notifications();
    if (rc != 0) {
        fprintf(stderr, "aio_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_cancel_and_concurrent_pipe();
    if (rc != 0) {
        fprintf(stderr, "aio_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    rc = check_lio_listio_and_fork();
    if (rc != 0) {
        fprintf(stderr, "aio_probe step %d failed (errno=%d)\n", rc, errno);
        return 1;
    }
    printf("MICROS_POSIX_AIO_PROBE_PASS\n");
    return 0;
}
