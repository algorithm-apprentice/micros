#define _XOPEN_SOURCE 700

#include <aio.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <fnmatch.h>
#include <ftw.h>
#include <iconv.h>
#include <inttypes.h>
#include <langinfo.h>
#include <libgen.h>
#include <limits.h>
#include <locale.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/resource.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include <wchar.h>
#include <wctype.h>
#if defined(_POSIX_MESSAGE_PASSING) && _POSIX_MESSAGE_PASSING > 0
#include <mqueue.h>
#endif

/*
 * Representative unchanged standard POSIX C17 multi-subsystem workload (ADR-0188, SOM-28).
 * Compiles and passes identically on host Linux (ASan/UBSan) and RISC-V64 micros under QEMU
 * with zero project-private headers and zero target #ifdef branches.
 */

static uint32_t fnv1a_u32(const unsigned char *data, size_t len)
{
    uint32_t h = UINT32_C(2166136261);

    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)data[i];
        h *= UINT32_C(16777619);
    }
    return h;
}

static int write_full_fd(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;

    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static int read_full_fd(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;
    size_t off = 0;

    while (off < len) {
        ssize_t r = read(fd, p + off, len - off);

        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

/* ---------- Workload 1: Multithreaded AF_INET TCP + pipe framed checksum server ---------- */

struct tcp_srv_ctx {
    int listen_fd;
    int ready_pipe_w;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int served;
    int failed;
};

struct tcp_frame_hdr {
    uint32_t seq;
    uint32_t len;
    uint32_t csum;
};

static void tcp_srv_fail(struct tcp_srv_ctx *ctx)
{
    (void)pthread_mutex_lock(&ctx->mu);
    ctx->failed = 1;
    (void)pthread_cond_signal(&ctx->cv);
    (void)pthread_mutex_unlock(&ctx->mu);
}

static void *tcp_server_thread(void *arg)
{
    struct tcp_srv_ctx *ctx = (struct tcp_srv_ctx *)arg;
    unsigned char payload[128];
    char go = 'R';

    if (write_full_fd(ctx->ready_pipe_w, &go, 1) != 0) {
        tcp_srv_fail(ctx);
        return NULL;
    }
    for (int round = 0; round < 2; ++round) {
        struct pollfd pfd = {.fd = ctx->listen_fd, .events = POLLIN, .revents = 0};
        int prc;
        int cfd;

        do {
            prc = poll(&pfd, 1, 5000);
        } while (prc < 0 && errno == EINTR);
        if (prc != 1 || (pfd.revents & POLLIN) == 0) {
            tcp_srv_fail(ctx);
            return NULL;
        }
        do {
            cfd = accept(ctx->listen_fd, NULL, NULL);
        } while (cfd < 0 && errno == EINTR);
        if (cfd < 0) {
            tcp_srv_fail(ctx);
            return NULL;
        }
        for (int msg = 0; msg < 3; ++msg) {
            struct tcp_frame_hdr hdr;
            uint32_t expect;

            if (read_full_fd(cfd, &hdr, sizeof(hdr)) != 0 || hdr.len > sizeof(payload)) {
                (void)close(cfd);
                tcp_srv_fail(ctx);
                return NULL;
            }
            if (read_full_fd(cfd, payload, hdr.len) != 0) {
                (void)close(cfd);
                tcp_srv_fail(ctx);
                return NULL;
            }
            expect = fnv1a_u32(payload, hdr.len);
            if (expect != hdr.csum) {
                (void)close(cfd);
                tcp_srv_fail(ctx);
                return NULL;
            }
            for (size_t i = 0; i < hdr.len; ++i) {
                payload[i] ^= 0x5AU;
            }
            hdr.csum = fnv1a_u32(payload, hdr.len);
            if (
                write_full_fd(cfd, &hdr, sizeof(hdr)) != 0
                || write_full_fd(cfd, payload, hdr.len) != 0
            ) {
                (void)close(cfd);
                tcp_srv_fail(ctx);
                return NULL;
            }
        }
        (void)close(cfd);
        (void)pthread_mutex_lock(&ctx->mu);
        ++ctx->served;
        (void)pthread_cond_signal(&ctx->cv);
        (void)pthread_mutex_unlock(&ctx->mu);
    }
    return NULL;
}

static __attribute__((noinline)) bool verify_sigpipe_epipe(void)
{
    int sp[2] = {-1, -1};
    char byte = 'x';
    ssize_t w;

    if (pipe(sp) != 0) return false;
    (void)close(sp[0]);
    errno = 0;
    w = write(sp[1], &byte, 1);
    (void)close(sp[1]);
    return w == -1 && errno == EPIPE;
}

#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
static __attribute__((noinline)) bool verify_rwlock_clocklock(void)
{
    pthread_rwlock_t rw;
    struct timespec dl;

    if (pthread_rwlock_init(&rw, NULL) != 0) return false;
    if (clock_gettime(CLOCK_MONOTONIC, &dl) != 0) {
        (void)pthread_rwlock_destroy(&rw);
        return false;
    }
    dl.tv_sec += 1;
    if (pthread_rwlock_clockrdlock(&rw, CLOCK_MONOTONIC, &dl) != 0) {
        (void)pthread_rwlock_destroy(&rw);
        return false;
    }
    if (pthread_rwlock_unlock(&rw) != 0) {
        (void)pthread_rwlock_destroy(&rw);
        return false;
    }
    if (pthread_rwlock_clockwrlock(&rw, CLOCK_MONOTONIC, &dl) != 0) {
        (void)pthread_rwlock_destroy(&rw);
        return false;
    }
    if (pthread_rwlock_unlock(&rw) != 0) {
        (void)pthread_rwlock_destroy(&rw);
        return false;
    }
    return pthread_rwlock_destroy(&rw) == 0;
}

struct underfork_sib_ctx {
    int ready_w;
    int stop_r;
    volatile sig_atomic_t ticks;
};

static volatile sig_atomic_t g_underfork_atfork_hits = 0;

static void underfork_atfork_bump(void)
{
    g_underfork_atfork_hits = 1;
}

static void *underfork_sibling_thread(void *arg)
{
    struct underfork_sib_ctx *ctx = (struct underfork_sib_ctx *)arg;
    struct pollfd pfd = {.fd = ctx->stop_r, .events = POLLIN, .revents = 0};
    char ch = 'S';

    (void)write_full_fd(ctx->ready_w, &ch, 1);
    for (;;) {
        int prc = poll(&pfd, 1, 20);

        if (prc > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            break;
        }
        ctx->ticks += 1;
        (void)sched_yield();
    }
    return NULL;
}

static __attribute__((noinline)) bool verify_mt_underfork(void)
{
    int ready_p[2] = {-1, -1};
    int stop_p[2] = {-1, -1};
    int child_p[2] = {-1, -1};
    struct underfork_sib_ctx ctx;
    pthread_t sib;
    bool sib_started = false;
    bool ok = false;
    char byte = 0;
    pid_t pid;

    g_underfork_atfork_hits = 0;
    if (pthread_atfork(underfork_atfork_bump, underfork_atfork_bump, underfork_atfork_bump) != 0) {
        return false;
    }
    if (pipe(ready_p) != 0 || pipe(stop_p) != 0 || pipe(child_p) != 0) {
        goto cleanup;
    }
    ctx.ready_w = ready_p[1];
    ctx.stop_r = stop_p[0];
    ctx.ticks = 0;
    if (pthread_create(&sib, NULL, underfork_sibling_thread, &ctx) != 0) {
        goto cleanup;
    }
    sib_started = true;
    if (read_full_fd(ready_p[0], &byte, 1) != 0 || byte != 'S') {
        goto cleanup;
    }

    /* Call _Fork() while sibling thread is live; child must be single-threaded without atfork handlers. */
    pid = _Fork();
    if (pid < 0) {
        goto cleanup;
    }
    if (pid == 0) {
        sig_atomic_t t0 = ctx.ticks;
        char msg = 'K';
        char got = 0;
        struct timespec nap = {.tv_sec = 0, .tv_nsec = 10000000L};

        if (g_underfork_atfork_hits != 0) {
            _exit(21);
        }
        /* Perform async-signal-safe pipe I/O + sleep; dead parent sibling must not run in child. */
        if (write_full_fd(child_p[1], &msg, 1) != 0 || read_full_fd(child_p[0], &got, 1) != 0 || got != 'K') {
            _exit(22);
        }
        (void)nanosleep(&nap, NULL);
        _exit((g_underfork_atfork_hits == 0 && ctx.ticks == t0) ? 0 : 23);
    }

    {
        int st = 0;

        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && g_underfork_atfork_hits == 0) {
            ok = true;
        }
    }

cleanup:
    if (sib_started) {
        char go = 'E';

        (void)write_full_fd(stop_p[1], &go, 1);
        (void)pthread_join(sib, NULL);
    }
    if (ready_p[0] >= 0) (void)close(ready_p[0]);
    if (ready_p[1] >= 0) (void)close(ready_p[1]);
    if (stop_p[0] >= 0) (void)close(stop_p[0]);
    if (stop_p[1] >= 0) (void)close(stop_p[1]);
    if (child_p[0] >= 0) (void)close(child_p[0]);
    if (child_p[1] >= 0) (void)close(child_p[1]);
    return ok;
}
#endif

static __attribute__((noinline)) bool workload_mt_tcp_service(void)
{
    struct sigaction sa;
    struct sigaction old_sa;
    bool sigpipe_saved = false;
    struct sockaddr_in addr;
    socklen_t alen = (socklen_t)sizeof(addr);
    int pfd[2] = {-1, -1};
    int lfd = -1;
    struct tcp_srv_ctx ctx;
    bool mu_init = false;
    bool cv_init = false;
    pthread_t th;
    bool ok = false;
    char ready = 0;
    int opt = 1;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPIPE, &sa, &old_sa) != 0) return false;
    sigpipe_saved = true;

    if (!verify_sigpipe_epipe()) goto done;
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
    if (!verify_rwlock_clocklock()) goto done;
    if (!verify_mt_underfork()) goto done;
#endif

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) goto done;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, (socklen_t)sizeof(opt));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (
        bind(lfd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0
        || listen(lfd, 4) != 0
        || getsockname(lfd, (struct sockaddr *)&addr, &alen) != 0
        || pipe(pfd) != 0
    ) {
        goto done;
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.listen_fd = lfd;
    ctx.ready_pipe_w = pfd[1];
    if (pthread_mutex_init(&ctx.mu, NULL) != 0) goto done;
    mu_init = true;
    if (pthread_cond_init(&ctx.cv, NULL) != 0) goto done;
    cv_init = true;
    if (pthread_create(&th, NULL, tcp_server_thread, &ctx) != 0) goto done;
    if (read_full_fd(pfd[0], &ready, 1) != 0 || ready != 'R') {
        goto join_out;
    }

    ok = true;
    for (int round = 0; round < 2 && ok; ++round) {
        int cfd = socket(AF_INET, SOCK_STREAM, 0);
        int crc;

        if (cfd < 0) {
            ok = false;
            break;
        }
        do {
            crc = connect(cfd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr));
        } while (crc != 0 && errno == EINTR);
        if (crc != 0) {
            (void)close(cfd);
            ok = false;
            break;
        }
        for (int msg = 0; msg < 3; ++msg) {
            unsigned char tx[48];
            unsigned char rx[48];
            struct tcp_frame_hdr hdr;
            struct tcp_frame_hdr rhdr;
            size_t mlen = (size_t)(16 + round * 8 + msg * 4);

            for (size_t i = 0; i < mlen; ++i) {
                tx[i] = (unsigned char)('A' + ((round * 13 + msg * 7 + (int)i) % 26));
            }
            hdr.seq = (uint32_t)(round * 10 + msg);
            hdr.len = (uint32_t)mlen;
            hdr.csum = fnv1a_u32(tx, mlen);
            if (
                write_full_fd(cfd, &hdr, sizeof(hdr)) != 0
                || write_full_fd(cfd, tx, mlen) != 0
                || read_full_fd(cfd, &rhdr, sizeof(rhdr)) != 0
                || rhdr.seq != hdr.seq
                || rhdr.len != hdr.len
                || read_full_fd(cfd, rx, mlen) != 0
                || rhdr.csum != fnv1a_u32(rx, mlen)
            ) {
                ok = false;
                break;
            }
            for (size_t i = 0; i < mlen; ++i) {
                if ((unsigned char)(rx[i] ^ 0x5AU) != tx[i]) {
                    ok = false;
                    break;
                }
            }
        }
        (void)close(cfd);
    }

    (void)pthread_mutex_lock(&ctx.mu);
    while (ok && ctx.served < 2 && !ctx.failed) {
        (void)pthread_cond_wait(&ctx.cv, &ctx.mu);
    }
    (void)pthread_mutex_unlock(&ctx.mu);

join_out:
    (void)pthread_join(th, NULL);
    if (ctx.failed || ctx.served != 2) {
        ok = false;
    }
done:
    if (cv_init) (void)pthread_cond_destroy(&ctx.cv);
    if (mu_init) (void)pthread_mutex_destroy(&ctx.mu);
    if (pfd[0] >= 0) (void)close(pfd[0]);
    if (pfd[1] >= 0) (void)close(pfd[1]);
    if (lfd >= 0) (void)close(lfd);
    if (sigpipe_saved) (void)sigaction(SIGPIPE, &old_sa, NULL);
    return ok;
}

/* ---------- Workload 2: Multiprocess COW + shm_open + sem_open + fcntl F_SETLKW + getrusage ---------- */

struct shared_board {
    uint32_t counter;
    uint32_t worker_sum[2];
};

static int lock_region(int fd, short type, off_t start, off_t len)
{
    struct flock fl;

    memset(&fl, 0, sizeof(fl));
    fl.l_type = type;
    fl.l_whence = SEEK_SET;
    fl.l_start = start;
    fl.l_len = len;
    while (fcntl(fd, F_SETLKW, &fl) != 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    return 0;
}

static __attribute__((noinline)) bool verify_ledger_contents(int ledger_fd)
{
    unsigned char raw[50];
    bool seen[2][5];

    memset(seen, 0, sizeof(seen));
    if (lseek(ledger_fd, 0, SEEK_SET) != 0 || read_full_fd(ledger_fd, raw, sizeof(raw)) != 0) {
        return false;
    }
    for (size_t i = 0; i < 10; ++i) {
        const unsigned char *rec = raw + i * 5U;
        int w;
        int iter;

        if (rec[0] != 'W' || rec[2] != ':' || rec[4] != '\n') {
            return false;
        }
        w = (int)(rec[1] - '0');
        iter = (int)(rec[3] - '0');
        if (w < 0 || w > 1 || iter < 0 || iter > 4 || seen[w][iter]) {
            return false;
        }
        seen[w][iter] = true;
    }
    for (int w = 0; w < 2; ++w) {
        for (int iter = 0; iter < 5; ++iter) {
            if (!seen[w][iter]) return false;
        }
    }
    return true;
}

static __attribute__((noinline)) bool workload_mp_shm_sem_flock(const char *scratch_dir)
{
    char shm_name[64];
    char sem_name[64];
    char ledger_path[128];
    int shm_fd = -1;
    int ledger_fd = -1;
    sem_t *sem = SEM_FAILED;
    struct shared_board *board = MAP_FAILED;
    pid_t kids[2] = {-1, -1};
    uint32_t cow_sentinel = UINT32_C(0xCAFEBABE);
    struct rusage ru;
    bool ok = false;

    (void)snprintf(shm_name, sizeof(shm_name), "/mc_%ld_shm", (long)getpid());
    (void)snprintf(sem_name, sizeof(sem_name), "/mc_%ld_sem", (long)getpid());
    (void)snprintf(ledger_path, sizeof(ledger_path), "%s/mc_%ld.led", scratch_dir, (long)getpid());

    (void)shm_unlink(shm_name);
    (void)sem_unlink(sem_name);
    (void)unlink(ledger_path);

    shm_fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (shm_fd < 0 || ftruncate(shm_fd, 4096) != 0) goto cleanup;
    board = (struct shared_board *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0
    );
    if (board == MAP_FAILED) goto cleanup;
    memset(board, 0, sizeof(*board));

    sem = sem_open(sem_name, O_CREAT | O_EXCL, 0600, 1);
    if (sem == SEM_FAILED) goto cleanup;

    ledger_fd = open(ledger_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (ledger_fd < 0) goto cleanup;

    for (int w = 0; w < 2; ++w) {
        pid_t pid;

        (void)fflush(stdout);
        (void)fflush(stderr);
        pid = fork();
        if (pid < 0) goto reap;
        if (pid == 0) {
            /* Mutate private COW variable; parent must retain original value. */
            cow_sentinel = (uint32_t)(w + 1);
            for (int iter = 0; iter < 5; ++iter) {
                char rec[8];

                while (sem_wait(sem) != 0) {
                    if (errno != EINTR) _exit(10);
                }
                board->counter += 1U;
                board->worker_sum[w] += (uint32_t)(iter + 1);
                if (sem_post(sem) != 0) _exit(11);

                if (lock_region(ledger_fd, F_WRLCK, 0, 0) != 0) _exit(12);
                (void)snprintf(rec, sizeof(rec), "W%d:%d\n", w, iter);
                if (lseek(ledger_fd, 0, SEEK_END) < 0 || write_full_fd(ledger_fd, rec, 5) != 0) {
                    _exit(13);
                }
                if (lock_region(ledger_fd, F_UNLCK, 0, 0) != 0) _exit(14);
            }
            _exit(cow_sentinel == (uint32_t)(w + 1) ? 0 : 15);
        }
        kids[w] = pid;
    }

    ok = true;
reap:
    for (int w = 0; w < 2; ++w) {
        if (kids[w] > 0) {
            int st = 0;

            while (waitpid(kids[w], &st, 0) < 0 && errno == EINTR) {}
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                ok = false;
            }
        }
    }
    if (ok) {
        struct stat lst;

        if (
            cow_sentinel != UINT32_C(0xCAFEBABE)
            || board->counter != 10U
            || board->worker_sum[0] != 15U
            || board->worker_sum[1] != 15U
            || fstat(ledger_fd, &lst) != 0
            || lst.st_size != 50
            || S_TYPEISSHM(&lst) != 0
            || S_TYPEISSEM(&lst) != 0
            || S_TYPEISMQ(&lst) != 0
            || !verify_ledger_contents(ledger_fd)
            || getrusage(RUSAGE_CHILDREN, &ru) != 0
            || ru.ru_utime.tv_sec < 0 || ru.ru_utime.tv_usec < 0 || ru.ru_utime.tv_usec >= 1000000
            || ru.ru_stime.tv_sec < 0 || ru.ru_stime.tv_usec < 0 || ru.ru_stime.tv_usec >= 1000000
        ) {
            ok = false;
        }
    }

cleanup:
    if (board != MAP_FAILED) (void)munmap(board, 4096);
    if (shm_fd >= 0) (void)close(shm_fd);
    if (sem != SEM_FAILED) (void)sem_close(sem);
    if (ledger_fd >= 0) (void)close(ledger_fd);
    (void)shm_unlink(shm_name);
    (void)sem_unlink(sem_name);
    (void)unlink(ledger_path);
    return ok;
}

/* ---------- Workload 3: POSIX profile sysconf + mqueue + regex/fnmatch + clocks ---------- */

static bool check_posix_option(int sc_name, long compile_val)
{
    long rt;

    errno = 0;
    rt = sysconf(sc_name);
    if (compile_val > 0) {
        return rt >= compile_val;
    }
    if (compile_val < 0) {
        return rt == -1 && errno == 0;
    }
    /* compile_val == 0: runtime-determined; either supported (>0) or unsupported (-1, errno==0). */
    return rt > 0 || (rt == -1 && errno == 0);
}

static __attribute__((noinline)) bool workload_uname_check(void)
{
    struct utsname *uts = (struct utsname *)malloc(sizeof(*uts));
    bool ok;

    if (uts == NULL) return false;
    ok = (uname(uts) == 0 && uts->sysname[0] != '\0');
    free(uts);
    return ok;
}

#if defined(_POSIX_MESSAGE_PASSING) && _POSIX_MESSAGE_PASSING > 0
static __attribute__((noinline)) bool workload_mqueue_check(void)
{
    char mq_name[64];
    struct mq_attr attr;
    mqd_t mq;
    char msg_buf[64];
    unsigned int prio = 0;
    ssize_t rlen;
    bool mq_ok = false;

    if (sysconf(_SC_MESSAGE_PASSING) < 200809L) {
        return false;
    }
    (void)snprintf(mq_name, sizeof(mq_name), "/mc_%ld_mq", (long)getpid());
    (void)mq_unlink(mq_name);
    memset(&attr, 0, sizeof(attr));
    attr.mq_maxmsg = 8;
    attr.mq_msgsize = 64;
    mq = mq_open(mq_name, O_RDWR | O_CREAT | O_EXCL, 0600, &attr);
    if (mq == (mqd_t)-1) return false;
    if (mq_send(mq, "low", 3, 1U) == 0 && mq_send(mq, "high", 4, 9U) == 0) {
        rlen = mq_receive(mq, msg_buf, sizeof(msg_buf), &prio);
        if (rlen == 4 && memcmp(msg_buf, "high", 4) == 0 && prio == 9U) {
            rlen = mq_receive(mq, msg_buf, sizeof(msg_buf), &prio);
            if (rlen == 3 && memcmp(msg_buf, "low", 3) == 0 && prio == 1U) {
                mq_ok = true;
            }
        }
    }
    (void)mq_close(mq);
    (void)mq_unlink(mq_name);
    return mq_ok;
}
#endif

static __attribute__((noinline)) bool workload_profile_mq_regex_clock(void)
{
    regex_t re;
    regmatch_t pm[3];
    struct timespec t0;
    struct timespec t1;
    struct timespec req = {.tv_sec = 0, .tv_nsec = 10000000L};
    struct timespec rem;

    /* Verify core POSIX.1-2024 compile-time vs runtime sysconf consistency. */
    {
        static const struct {
            int sc;
            long val;
        } opts[] = {
            {_SC_VERSION, _POSIX_VERSION},
            {_SC_2_VERSION, _POSIX2_VERSION},
            {_SC_JOB_CONTROL, _POSIX_JOB_CONTROL},
            {_SC_SAVED_IDS, _POSIX_SAVED_IDS},
            {_SC_THREADS, _POSIX_THREADS},
            {_SC_THREAD_ATTR_STACKADDR, _POSIX_THREAD_ATTR_STACKADDR},
            {_SC_THREAD_ATTR_STACKSIZE, _POSIX_THREAD_ATTR_STACKSIZE},
            {_SC_THREAD_PROCESS_SHARED, _POSIX_THREAD_PROCESS_SHARED},
            {_SC_TIMERS, _POSIX_TIMERS},
            {_SC_MONOTONIC_CLOCK, _POSIX_MONOTONIC_CLOCK},
            {_SC_CLOCK_SELECTION, _POSIX_CLOCK_SELECTION},
            {_SC_TIMEOUTS, _POSIX_TIMEOUTS},
            {_SC_MAPPED_FILES, _POSIX_MAPPED_FILES},
            {_SC_MEMORY_PROTECTION, _POSIX_MEMORY_PROTECTION},
            {_SC_SHARED_MEMORY_OBJECTS, _POSIX_SHARED_MEMORY_OBJECTS},
            {_SC_SEMAPHORES, _POSIX_SEMAPHORES},
            {_SC_MESSAGE_PASSING, _POSIX_MESSAGE_PASSING},
            {_SC_FSYNC, _POSIX_FSYNC},
            {_SC_BARRIERS, _POSIX_BARRIERS},
            {_SC_SPIN_LOCKS, _POSIX_SPIN_LOCKS},
            {_SC_READER_WRITER_LOCKS, _POSIX_READER_WRITER_LOCKS},
            {_SC_REGEXP, _POSIX_REGEXP},
            {_SC_SHELL, _POSIX_SHELL},
            {_SC_THREAD_SAFE_FUNCTIONS, _POSIX_THREAD_SAFE_FUNCTIONS},
            {_SC_CPUTIME, _POSIX_CPUTIME},
            {_SC_THREAD_CPUTIME, _POSIX_THREAD_CPUTIME},
            {_SC_REALTIME_SIGNALS, _POSIX_REALTIME_SIGNALS},
            {_SC_ASYNCHRONOUS_IO, _POSIX_ASYNCHRONOUS_IO},
            {_SC_PRIORITIZED_IO, _POSIX_PRIORITIZED_IO},
            {_SC_SYNCHRONIZED_IO, _POSIX_SYNCHRONIZED_IO},
            {_SC_RAW_SOCKETS, _POSIX_RAW_SOCKETS},
            {_SC_IPV6, _POSIX_IPV6},
            {_SC_SPAWN, _POSIX_SPAWN},
            {_SC_MEMLOCK, _POSIX_MEMLOCK},
#ifdef _POSIX_MEMLOCK_RANGE
            {_SC_MEMLOCK_RANGE, _POSIX_MEMLOCK_RANGE},
#endif
            {_SC_TYPED_MEMORY_OBJECTS, _POSIX_TYPED_MEMORY_OBJECTS},
#ifdef _POSIX_V8_LP64_OFF64
            {_SC_V8_LP64_OFF64, _POSIX_V8_LP64_OFF64},
            {_SC_V8_LPBIG_OFFBIG, _POSIX_V8_LPBIG_OFFBIG},
            {_SC_V8_ILP32_OFF32, _POSIX_V8_ILP32_OFF32},
            {_SC_V8_ILP32_OFFBIG, _POSIX_V8_ILP32_OFFBIG},
#endif
        };

        if (sysconf(_SC_PAGESIZE) < 4096L || !workload_uname_check()) {
            return false;
        }
        for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
            if (!check_posix_option(opts[i].sc, opts[i].val)) {
                return false;
            }
        }
    }
    errno = 0;
    if (sysconf(99999) != -1 || errno != EINVAL) {
        return false;
    }

#if defined(_POSIX_MESSAGE_PASSING) && _POSIX_MESSAGE_PASSING > 0
    if (!workload_mqueue_check()) {
        return false;
    }
#endif

    /* ERE capture + fnmatch */
    if (regcomp(&re, "^([a-z]+)-([0-9]{4})$", REG_EXTENDED) != 0) {
        return false;
    }
    if (
        regexec(&re, "posix-2024", 3, pm, 0) != 0
        || pm[1].rm_so != 0 || pm[1].rm_eo != 5
        || pm[2].rm_so != 6 || pm[2].rm_eo != 10
        || fnmatch("*.c", "workload.c", 0) != 0
        || fnmatch("*.c", "workload.h", 0) != FNM_NOMATCH
    ) {
        regfree(&re);
        return false;
    }
    regfree(&re);

    /* Monotonic clock + nanosleep (with EINTR remainder retry) */
    if (clock_gettime(CLOCK_MONOTONIC, &t0) != 0) {
        return false;
    }
    while (nanosleep(&req, &rem) != 0) {
        if (errno != EINTR) return false;
        req = rem;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &t1) != 0) {
        return false;
    }
    if ((t1.tv_sec - t0.tv_sec) * INT64_C(1000000000) + (t1.tv_nsec - t0.tv_nsec) < INT64_C(10000000)) {
        return false;
    }
    return true;
}

static bool check_posix_limit_at_least(int sc_name, long min_val)
{
    long v;

    errno = 0;
    v = sysconf(sc_name);
    if (v == -1L && errno == 0) {
        return true; /* Indeterminate / unlimited on host (e.g. Linux glibc). */
    }
    return v >= min_val;
}

struct ceiling_gate {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int arrived;
    int release;
    int fenv_failures;
};

static void *ceiling_gate_worker(void *arg)
{
    struct ceiling_gate *g = (struct ceiling_gate *)arg;
    int bad = 0;

    if (fesetround(FE_UPWARD) != 0 || fegetround() != FE_UPWARD) {
        bad = 1;
    }
    (void)pthread_mutex_lock(&g->mu);
    if (bad != 0) {
        ++g->fenv_failures;
    }
    ++g->arrived;
    (void)pthread_cond_broadcast(&g->cv);
    while (g->release == 0) {
        (void)pthread_cond_wait(&g->cv, &g->mu);
    }
    if (fegetround() != FE_UPWARD) {
        ++g->fenv_failures;
    }
    (void)pthread_mutex_unlock(&g->mu);
    return NULL;
}

static __attribute__((noinline)) bool workload_minimum_ceilings(void)
{
    /* 1. Verify POSIX.1-2024 minimum constant ceilings via sysconf() and getrlimit(). */
    struct rlimit rl;

    if (
        !check_posix_limit_at_least(_SC_OPEN_MAX, _POSIX_OPEN_MAX)
        || !check_posix_limit_at_least(_SC_CHILD_MAX, _POSIX_CHILD_MAX)
        || !check_posix_limit_at_least(_SC_SEM_NSEMS_MAX, _POSIX_SEM_NSEMS_MAX)
        || !check_posix_limit_at_least(_SC_THREAD_KEYS_MAX, _POSIX_THREAD_KEYS_MAX)
        || !check_posix_limit_at_least(_SC_THREAD_THREADS_MAX, _POSIX_THREAD_THREADS_MAX)
        || !check_posix_limit_at_least(_SC_HOST_NAME_MAX, 64L)
        || !check_posix_limit_at_least(_SC_STREAM_MAX, _POSIX_STREAM_MAX)
        || getrlimit(RLIMIT_NOFILE, &rl) != 0
        || (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < (rlim_t)_POSIX_OPEN_MAX)
    ) {
        return false;
    }

    /* 2. Open 24 simultaneous FDs and verify poll() on a high-numbered FD (>= 20). */
    int pfd[2] = {-1, -1};
    int dups[22];
    int n_dups = 0;
    bool fd_ok = false;

    for (int i = 0; i < 22; ++i) {
        dups[i] = -1;
    }
    if (pipe(pfd) != 0) {
        return false;
    }
    for (int i = 0; i < 22; ++i) {
        int d = dup(pfd[0]);

        if (d < 0) {
            goto fd_cleanup;
        }
        dups[n_dups++] = d;
    }
    {
        int hi_fd = dups[n_dups - 1];
        struct pollfd pf = {.fd = hi_fd, .events = POLLIN, .revents = 0};
        char ch = 'Z';
        char got = 0;

        if (hi_fd >= 20 && write(pfd[1], &ch, 1) == 1
            && poll(&pf, 1, 500) == 1 && (pf.revents & POLLIN) != 0
            && read(hi_fd, &got, 1) == 1 && got == 'Z') {
            fd_ok = true;
        }
    }
fd_cleanup:
    for (int i = 0; i < n_dups; ++i) {
        (void)close(dups[i]);
    }
    (void)close(pfd[0]);
    (void)close(pfd[1]);
    if (!fd_ok) {
        return false;
    }

    /* 3. Create 128 simultaneous pthread_key_t TLS keys (>= _POSIX_THREAD_KEYS_MAX). */
    pthread_key_t *keys = (pthread_key_t *)calloc(128U, sizeof(*keys));
    int created_keys = 0;
    bool keys_ok = (keys != NULL);

    for (int i = 0; keys_ok && i < 128; ++i) {
        if (pthread_key_create(&keys[i], NULL) != 0) {
            keys_ok = false;
            break;
        }
        ++created_keys;
    }
    if (keys_ok) {
        if (
            pthread_setspecific(keys[0], (void *)(uintptr_t)0x101U) != 0
            || pthread_setspecific(keys[127], (void *)(uintptr_t)0x202U) != 0
            || pthread_getspecific(keys[0]) != (void *)(uintptr_t)0x101U
            || pthread_getspecific(keys[127]) != (void *)(uintptr_t)0x202U
        ) {
            keys_ok = false;
        }
    }
    for (int i = 0; i < created_keys; ++i) {
        (void)pthread_key_delete(keys[i]);
    }
    free(keys);
    if (!keys_ok) {
        return false;
    }

    /* 4. Create 256 simultaneous unnamed semaphores (>= _POSIX_SEM_NSEMS_MAX). */
    sem_t *unnamed_sems = (sem_t *)calloc(256U, sizeof(*unnamed_sems));
    int inited_sems = 0;
    bool sems_ok = (unnamed_sems != NULL);

    for (int i = 0; sems_ok && i < 256; ++i) {
        if (sem_init(&unnamed_sems[i], 0, 0U) != 0) {
            sems_ok = false;
            break;
        }
        ++inited_sems;
    }
    if (sems_ok) {
        if (
            sem_post(&unnamed_sems[0]) != 0 || sem_wait(&unnamed_sems[0]) != 0
            || sem_post(&unnamed_sems[255]) != 0 || sem_wait(&unnamed_sems[255]) != 0
        ) {
            sems_ok = false;
        }
    }
    for (int i = 0; i < inited_sems; ++i) {
        (void)sem_destroy(&unnamed_sems[i]);
    }
    free(unnamed_sems);
    if (!sems_ok) {
        return false;
    }

    /* 5. Run 18 simultaneous workers (> old 16-slot limit) with deadlock-free gate and
     *    <fenv.h> rounding isolation across thread slots >= 16! */
    enum { CEILING_WORKERS = 18 };
    static pthread_t workers[CEILING_WORKERS];
    struct ceiling_gate gate;
    int saved_round = fegetround();
    int spawned = 0;
    bool main_fenv_ok = false;

    memset(&gate, 0, sizeof(gate));
    if (pthread_mutex_init(&gate.mu, NULL) != 0) {
        return false;
    }
    if (pthread_cond_init(&gate.cv, NULL) != 0) {
        (void)pthread_mutex_destroy(&gate.mu);
        return false;
    }
    (void)fesetround(FE_TOWARDZERO);
    for (int i = 0; i < CEILING_WORKERS; ++i) {
        if (pthread_create(&workers[i], NULL, ceiling_gate_worker, &gate) != 0) {
            break;
        }
        ++spawned;
    }
    (void)pthread_mutex_lock(&gate.mu);
    while (gate.arrived < spawned) {
        (void)pthread_cond_wait(&gate.cv, &gate.mu);
    }
    main_fenv_ok = (fegetround() == FE_TOWARDZERO);
    gate.release = 1;
    (void)pthread_cond_broadcast(&gate.cv);
    (void)pthread_mutex_unlock(&gate.mu);
    for (int i = 0; i < spawned; ++i) {
        (void)pthread_join(workers[i], NULL);
    }
    (void)fesetround(saved_round >= 0 ? saved_round : FE_TONEAREST);
    (void)pthread_cond_destroy(&gate.cv);
    (void)pthread_mutex_destroy(&gate.mu);
    return spawned == CEILING_WORKERS && main_fenv_ok && gate.fenv_failures == 0;
}

struct sio_lock_test_ctx {
    FILE *fp;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int tried;
    int trylock_failed_ok;
    int write_ok;
};

static void *sio_lock_worker(void *arg)
{
    struct sio_lock_test_ctx *c = (struct sio_lock_test_ctx *)arg;
    const char *msg = "BBBB\n";
    int try_rc = ftrylockfile(c->fp);

    (void)pthread_mutex_lock(&c->mu);
    c->trylock_failed_ok = (try_rc != 0) ? 1 : 0;
    c->tried = 1;
    (void)pthread_cond_signal(&c->cv);
    (void)pthread_mutex_unlock(&c->mu);

    if (try_rc == 0) {
        funlockfile(c->fp);
        return NULL;
    }
    flockfile(c->fp);
    c->write_ok = 1;
    for (size_t i = 0; msg[i] != '\0'; ++i) {
        if (putc_unlocked((unsigned char)msg[i], c->fp) == EOF) {
            c->write_ok = 0;
        }
        (void)sched_yield();
    }
    if (fflush(c->fp) != 0) {
        c->write_ok = 0;
    }
    funlockfile(c->fp);
    return NULL;
}

static __attribute__((noinline)) bool workload_calendar_time_sub(void)
{
    struct tm tm;
    char buf[96];
    char saved_tz[64];
    const char *old_tz = getenv("TZ");
    bool had_old_tz = false;
    bool ok = false;

    if (old_tz != NULL && strlen(old_tz) < sizeof(saved_tz)) {
        memcpy(saved_tz, old_tz, strlen(old_tz) + 1U);
        had_old_tz = true;
    }

    /* 1. UTC gmtime_r across epoch, leap day 2024, pre-1970, and post-Y2038 */
    {
        time_t t0 = 0;
        time_t t_leap = 1709220600;
        time_t t_pre = -86400;
        time_t t_2038 = (time_t)2147483648LL;

        if (
            gmtime_r(&t0, &tm) != &tm
            || tm.tm_year != 70 || tm.tm_mon != 0 || tm.tm_mday != 1 || tm.tm_wday != 4
            || gmtime_r(&t_leap, &tm) != &tm
            || tm.tm_year != 124 || tm.tm_mon != 1 || tm.tm_mday != 29
            || tm.tm_hour != 15 || tm.tm_min != 30
            || gmtime_r(&t_pre, &tm) != &tm
            || tm.tm_year != 69 || tm.tm_mon != 11 || tm.tm_mday != 31
            || gmtime_r(&t_2038, &tm) != &tm
            || tm.tm_year != 138 || tm.tm_mon != 0 || tm.tm_mday != 19
            || tm.tm_hour != 3 || tm.tm_min != 14 || tm.tm_sec != 8
        ) {
            goto restore_tz;
        }
    }

    /* 2. POSIX TZ + DST + localtime_r + mktime + difftime + strftime + asctime_r + ctime_r */
    if (setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1) != 0) {
        goto restore_tz;
    }
    tzset();
    if (strcmp(tzname[0], "EST") != 0 || strcmp(tzname[1], "EDT") != 0) {
        goto restore_tz;
    }
    {
        time_t winter = 1768496400; /* 2026-01-15 17:00:00 UTC == 12:00:00 EST */
        time_t summer = 1783188309; /* 2026-07-04 18:05:09 UTC == 14:05:09 EDT */
        struct tm mk_in;
        char asc[32];

        if (
            localtime_r(&winter, &tm) != &tm
            || tm.tm_hour != 12 || tm.tm_isdst != 0
            || strftime(buf, sizeof(buf), "%F %T %Z %z", &tm) == 0
            || strcmp(buf, "2026-01-15 12:00:00 EST -0500") != 0
        ) {
            goto restore_tz;
        }
        if (
            localtime_r(&summer, &tm) != &tm
            || tm.tm_hour != 14 || tm.tm_min != 5 || tm.tm_sec != 9 || tm.tm_isdst != 1
            || strftime(buf, sizeof(buf), "%F %T %Z %z %G-W%V", &tm) == 0
            || strcmp(buf, "2026-07-04 14:05:09 EDT -0400 2026-W27") != 0
        ) {
            goto restore_tz;
        }
        memset(&mk_in, 0, sizeof(mk_in));
        mk_in.tm_year = 126;
        mk_in.tm_mon = 6;
        mk_in.tm_mday = 4;
        mk_in.tm_hour = 14;
        mk_in.tm_min = 4;
        mk_in.tm_sec = 69; /* normalizes to 14:05:09 */
        mk_in.tm_isdst = -1;
        if (
            mktime(&mk_in) != summer
            || mk_in.tm_min != 5 || mk_in.tm_sec != 9 || mk_in.tm_isdst != 1
        ) {
            goto restore_tz;
        }
        if (difftime(summer, winter) != 14691909.0) {
            goto restore_tz;
        }
        if (
            asctime_r(&mk_in, asc) != asc
            || strcmp(asc, "Sat Jul  4 14:05:09 2026\n") != 0
            || ctime_r(&summer, asc) != asc
            || strcmp(asc, "Sat Jul  4 14:05:09 2026\n") != 0
            || gmtime(&summer) == NULL
            || localtime(&summer) == NULL
            || strcmp(ctime(&summer), "Sat Jul  4 14:05:09 2026\n") != 0
            || strcmp(asctime(localtime(&summer)), "Sat Jul  4 14:05:09 2026\n") != 0
        ) {
            goto restore_tz;
        }
        if (clock() == (clock_t)-1) {
            goto restore_tz;
        }
    }
    ok = true;

restore_tz:
    if (had_old_tz) {
        (void)setenv("TZ", saved_tz, 1);
    } else {
        (void)unsetenv("TZ");
    }
    tzset();
    return ok;
}

struct sio_cancel_ctx {
    FILE *rfp;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int started;
};

static void *sio_cancel_reader(void *arg)
{
    struct sio_cancel_ctx *c = (struct sio_cancel_ctx *)arg;
    char line[32];

    (void)pthread_mutex_lock(&c->mu);
    c->started = 1;
    (void)pthread_cond_signal(&c->cv);
    (void)pthread_mutex_unlock(&c->mu);
    (void)fgets(line, (int)sizeof(line), c->rfp);
    return NULL;
}

static __attribute__((noinline)) bool workload_stdio_cancel_unlock_sub(void)
{
    int pfd[2] = {-1, -1};
    FILE *rfp = NULL;
    struct sio_cancel_ctx cctx;
    pthread_t th;
    void *ret = NULL;
    bool ok = false;

    if (pipe(pfd) != 0) {
        return false;
    }
    rfp = fdopen(pfd[0], "r");
    if (rfp == NULL) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return false;
    }
    memset(&cctx, 0, sizeof(cctx));
    cctx.rfp = rfp;
    if (pthread_mutex_init(&cctx.mu, NULL) != 0) {
        (void)fclose(rfp);
        (void)close(pfd[1]);
        return false;
    }
    if (pthread_cond_init(&cctx.cv, NULL) != 0) {
        (void)pthread_mutex_destroy(&cctx.mu);
        (void)fclose(rfp);
        (void)close(pfd[1]);
        return false;
    }
    if (pthread_create(&th, NULL, sio_cancel_reader, &cctx) == 0) {
        (void)pthread_mutex_lock(&cctx.mu);
        while (cctx.started == 0) {
            (void)pthread_cond_wait(&cctx.cv, &cctx.mu);
        }
        (void)pthread_mutex_unlock(&cctx.mu);
        while (ftrylockfile(rfp) == 0) {
            funlockfile(rfp);
            (void)sched_yield();
        }
        if (
            pthread_cancel(th) == 0
            && pthread_join(th, &ret) == 0
            && ret == PTHREAD_CANCELED
            && fflush(NULL) == 0
        ) {
            ok = true;
        }
    }
    (void)pthread_cond_destroy(&cctx.cv);
    (void)pthread_mutex_destroy(&cctx.mu);
    if (fclose(rfp) != 0) {
        ok = false;
    }
    (void)close(pfd[1]);
    return ok;
}

static __attribute__((noinline)) bool workload_stdio_lock_and_tsf_sub(const char *scratch_dir)
{
    char path[128];
    FILE *fp;
    struct sio_lock_test_ctx ctx;
    pthread_t th;
    bool ok = false;

    if (
        !check_posix_option(_SC_THREAD_SAFE_FUNCTIONS, _POSIX_THREAD_SAFE_FUNCTIONS)
        || sysconf(_SC_THREAD_SAFE_FUNCTIONS) < 200809L
        || !check_posix_limit_at_least(_SC_TZNAME_MAX, _POSIX_TZNAME_MAX)
    ) {
        return false;
    }

    /* 1. rand_r determinism across independent seeds */
    {
        unsigned int s1 = 12345U;
        unsigned int s2 = 12345U;
        unsigned int s3 = 54321U;
        int a1 = rand_r(&s1);
        int a2 = rand_r(&s1);
        int b1 = rand_r(&s2);
        int b2 = rand_r(&s2);
        int c1 = rand_r(&s3);

        if (a1 != b1 || a2 != b2 || a1 < 0 || a1 > RAND_MAX || c1 < 0 || c1 > RAND_MAX) {
            return false;
        }
    }

    /* 2. getlogin_r (ERANGE on 0-byte and 1-byte buffers + non-empty name when login context exists) */
    {
        char tiny[1];
        char lname[LOGIN_NAME_MAX];
        int rc_zero = getlogin_r(tiny, 0);
        int rc_small = getlogin_r(tiny, sizeof(tiny));
        int rc_ok = getlogin_r(lname, sizeof(lname));

        if (rc_ok == 0) {
            if (lname[0] == '\0' || rc_zero != ERANGE || rc_small != ERANGE) {
                return false;
            }
        } else if (rc_ok != ENXIO && rc_ok != ENOENT && rc_ok != ENOTTY) {
            return false;
        }
    }

    /* 3. Recursive flockfile/ftrylockfile/funlockfile + cross-thread non-interleaving + *_unlocked */
    (void)snprintf(path, sizeof(path), "%s/sio_%ld.txt", scratch_dir, (long)getpid());
    fp = fopen(path, "w+");
    if (fp == NULL) {
        return false;
    }
    memset(&ctx, 0, sizeof(ctx));
    ctx.fp = fp;
    if (pthread_mutex_init(&ctx.mu, NULL) != 0) {
        (void)fclose(fp);
        (void)unlink(path);
        return false;
    }
    if (pthread_cond_init(&ctx.cv, NULL) != 0) {
        (void)pthread_mutex_destroy(&ctx.mu);
        (void)fclose(fp);
        (void)unlink(path);
        return false;
    }

    flockfile(fp);
    if (ftrylockfile(fp) != 0) {
        funlockfile(fp);
        goto sio_cleanup;
    }
    if (pthread_create(&th, NULL, sio_lock_worker, &ctx) != 0) {
        funlockfile(fp);
        funlockfile(fp);
        goto sio_cleanup;
    }
    (void)pthread_mutex_lock(&ctx.mu);
    while (ctx.tried == 0) {
        (void)pthread_cond_wait(&ctx.cv, &ctx.mu);
    }
    (void)pthread_mutex_unlock(&ctx.mu);

    {
        const char *msg = "AAAA\n";

        for (size_t i = 0; msg[i] != '\0'; ++i) {
            if (putc_unlocked((unsigned char)msg[i], fp) == EOF) {
                funlockfile(fp);
                funlockfile(fp);
                (void)pthread_join(th, NULL);
                goto sio_cleanup;
            }
            (void)sched_yield();
        }
        (void)fflush(fp);
    }
    /* Release both recursive acquisitions so worker can acquire fp! */
    funlockfile(fp);
    funlockfile(fp);
    (void)pthread_join(th, NULL);

    if (ctx.trylock_failed_ok != 0 && ctx.write_ok != 0) {
        char got[16];
        size_t n = 0;
        int ch;

        rewind(fp);
        flockfile(fp);
        while (n + 1U < sizeof(got) && (ch = getc_unlocked(fp)) != EOF) {
            got[n++] = (char)ch;
        }
        funlockfile(fp);
        got[n] = '\0';
        ok = (strcmp(got, "AAAA\nBBBB\n") == 0);
    }

sio_cleanup:
    (void)pthread_cond_destroy(&ctx.cv);
    (void)pthread_mutex_destroy(&ctx.mu);
    (void)fclose(fp);
    (void)unlink(path);
    return ok;
}

static __attribute__((noinline)) bool workload_wchar_wctype_sub(const char *scratch_dir)
{
    bool ok = false;
    char path[128];
    FILE *fp = NULL;

    /* 1. C.UTF-8 locale, env precedence (LC_CTYPE), nl_langinfo(CODESET), MB_CUR_MAX, locale_t */
    if (setlocale(LC_ALL, "bogus.UTF-8") != NULL) {
        return false;
    }
    {
        char saved_all[32];
        char saved_ctype[32];
        char saved_lang[32];
        bool had_all = false;
        bool had_ctype = false;
        bool had_lang = false;
        const char *v;
        bool env_ok = false;

        v = getenv("LC_ALL");
        if (v != NULL && strlen(v) < sizeof(saved_all)) {
            memcpy(saved_all, v, strlen(v) + 1U);
            had_all = true;
        }
        v = getenv("LC_CTYPE");
        if (v != NULL && strlen(v) < sizeof(saved_ctype)) {
            memcpy(saved_ctype, v, strlen(v) + 1U);
            had_ctype = true;
        }
        v = getenv("LANG");
        if (v != NULL && strlen(v) < sizeof(saved_lang)) {
            memcpy(saved_lang, v, strlen(v) + 1U);
            had_lang = true;
        }
        if (
            unsetenv("LC_ALL") == 0
            && setenv("LANG", "C", 1) == 0
            && setenv("LC_CTYPE", "C.UTF-8", 1) == 0
            && setlocale(LC_ALL, "") != NULL
            && MB_CUR_MAX >= 4
            && strcmp(nl_langinfo(CODESET), "UTF-8") == 0
        ) {
            env_ok = true;
        }
        if (had_all) (void)setenv("LC_ALL", saved_all, 1);
        else (void)unsetenv("LC_ALL");
        if (had_ctype) (void)setenv("LC_CTYPE", saved_ctype, 1);
        else (void)unsetenv("LC_CTYPE");
        if (had_lang) (void)setenv("LANG", saved_lang, 1);
        else (void)unsetenv("LANG");
        if (!env_ok) {
            goto restore_locale;
        }
    }
    if (setlocale(LC_ALL, "C.UTF-8") == NULL) {
        return false;
    }
    if (MB_CUR_MAX < 4 || strcmp(nl_langinfo(CODESET), "UTF-8") != 0) {
        goto restore_locale;
    }
    {
        locale_t loc = newlocale(LC_CTYPE_MASK, "C", (locale_t)0);
        locale_t empty_loc = newlocale(0, "C", (locale_t)0);

        if (
            loc == (locale_t)0
            || empty_loc == (locale_t)0
            || newlocale(LC_CTYPE_MASK, "bogus.UTF-8", (locale_t)0) != (locale_t)0
        ) {
            if (loc != (locale_t)0) freelocale(loc);
            if (empty_loc != (locale_t)0) freelocale(empty_loc);
            goto restore_locale;
        }
        freelocale(empty_loc);
        locale_t prev = uselocale(loc);

        if (prev != LC_GLOBAL_LOCALE || MB_CUR_MAX != 1) {
            (void)uselocale(LC_GLOBAL_LOCALE);
            freelocale(loc);
            goto restore_locale;
        }
        (void)uselocale(LC_GLOBAL_LOCALE);
        freelocale(loc);
        if (MB_CUR_MAX < 4) {
            goto restore_locale;
        }
    }

    /* 2. Incremental mbrtowc, wcrtomb, mbsrtowcs, wcsrtombs, mbstowcs, wcstombs, EILSEQ */
    {
        const char utf8[] = "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
        mbstate_t st;
        wchar_t wc = 0;
        wchar_t wbuf[16];
        char mbuf[32];
        const char *msrc = utf8;
        const wchar_t *wsrc;

        memset(&st, 0, sizeof(st));
        if (!mbsinit(&st)) {
            goto restore_locale;
        }
        if (
            mbrtowc(&wc, utf8 + 3, 1, &st) != (size_t)-2
            || mbsinit(&st)
            || mbrtowc(&wc, utf8 + 4, 1, &st) != (size_t)-2
            || mbrtowc(&wc, utf8 + 5, 1, &st) != 1U
            || wc != (wchar_t)0x20AC
            || !mbsinit(&st)
        ) {
            goto restore_locale;
        }
        errno = 0;
        if (mbrtowc(&wc, "\xED\xA0\x80", 3, &st) != (size_t)-1 || errno != EILSEQ) {
            goto restore_locale;
        }
        memset(&st, 0, sizeof(st));
        if (
            mbsrtowcs(wbuf, &msrc, 16, &st) != 4U
            || msrc != NULL
            || wbuf[0] != L'A' || wbuf[1] != (wchar_t)0x00E9
            || wbuf[2] != (wchar_t)0x20AC || wbuf[3] != (wchar_t)0x1F600 || wbuf[4] != L'\0'
        ) {
            goto restore_locale;
        }
        wsrc = wbuf;
        memset(&st, 0, sizeof(st));
        if (
            wcsrtombs(mbuf, &wsrc, sizeof(mbuf), &st) != sizeof(utf8) - 1U
            || wsrc != NULL
            || strcmp(mbuf, utf8) != 0
        ) {
            goto restore_locale;
        }
        if (btowc('Z') != L'Z' || wctob(L'Z') != 'Z' || wctob((wint_t)0x20AC) != EOF) {
            goto restore_locale;
        }
        /* <stdlib.h> mblen, mbtowc, wctomb, mbstowcs, wcstombs */
        if (
            mblen(utf8 + 3, 3) != 3
            || mbtowc(&wc, utf8 + 3, 3) != 3 || wc != (wchar_t)0x20AC
            || wctomb(mbuf, (wchar_t)0x20AC) != 3 || memcmp(mbuf, "\xE2\x82\xAC", 3) != 0
            || mbstowcs(wbuf, utf8, 16) != 4U
            || wcstombs(mbuf, wbuf, sizeof(mbuf)) != sizeof(utf8) - 1U
            || strcmp(mbuf, utf8) != 0
        ) {
            goto restore_locale;
        }
    }

    /* 3. Wide strings, memory, numbers (long/float ERANGE), swprintf edge cases, wcsftime, wctype */
    {
        wchar_t *buf = (wchar_t *)calloc(128U, sizeof(wchar_t));
        wchar_t tokbuf[32];
        wchar_t *tok_st = NULL;
        wchar_t *endp = NULL;
        wctype_t wt_alpha = wctype("alpha");
        wctrans_t tr_up = wctrans("toupper");
        wchar_t *long_num;
        bool sub3_ok = false;

        if (buf == NULL) {
            goto restore_locale;
        }
        wcscpy(buf, L"alpha");
        wcscat(buf, L":beta");
        if (
            wcslen(buf) != 10U
            || wcscmp(buf, L"alpha:beta") != 0
            || wcschr(buf, L':') != buf + 5
            || wcsstr(buf, L"beta") != buf + 6
            || wmemcmp(buf, L"alpha", 5) != 0
        ) {
            free(buf);
            goto restore_locale;
        }
        wcscpy(tokbuf, L"one,two");
        wchar_t *t1 = wcstok(tokbuf, L",", &tok_st);
        wchar_t *t2 = wcstok(NULL, L",", &tok_st);

        if (t1 == NULL || t2 == NULL || wcscmp(t1, L"one") != 0 || wcscmp(t2, L"two") != 0) {
            free(buf);
            goto restore_locale;
        }
        /* Regression: >127-char numeric input + wcstof ERANGE */
        long_num = (wchar_t *)calloc(140U, sizeof(wchar_t));
        if (long_num == NULL) {
            free(buf);
            goto restore_locale;
        }
        wmemset(long_num, L'0', 130U);
        wcscpy(long_num + 130, L"42xyz");
        long lv = wcstol(long_num, &endp, 10);
        bool long_ok = (lv == 42L && endp == long_num + 132);
        free(long_num);
        if (!long_ok) {
            free(buf);
            goto restore_locale;
        }
        errno = 0;
        {
            float fv = wcstof(L"1e100", &endp);

            if (errno != ERANGE || !(fv > 1e38f) || endp == NULL || *endp != L'\0') {
                free(buf);
                goto restore_locale;
            }
        }
        /* Regression: swprintf width containing '0', negative '*' width, >95 char width, overflow, narrow %c EILSEQ */
        if (
            swprintf(buf, 64, L"%ls=%d %#x", L"k", 7, 0x2aU) != 8
            || wcscmp(buf, L"k=7 0x2a") != 0
            || swprintf(buf, 64, L"%10d", 42) != 10
            || wcscmp(buf, L"        42") != 0
            || swprintf(buf, 64, L"%*d", -6, 42) != 6
            || wcscmp(buf, L"42    ") != 0
            || swprintf(buf, 4, L"%10d", 42) != -1
            || swprintf(buf, 128, L"%100d", 7) != 100
            || buf[99] != L'7' || buf[0] != L' '
        ) {
            free(buf);
            goto restore_locale;
        }
        errno = 0;
        if (
            btowc(0xFF) != WEOF
            || swprintf(buf, 16, L"%c", 'Q') != 1 || buf[0] != L'Q'
            || swprintf(buf, 16, L"%s", "\xFF") != -1 || errno != EILSEQ
        ) {
            free(buf);
            goto restore_locale;
        }
        {
            struct tm t0;
            time_t epoch = 0;

            if (
                gmtime_r(&epoch, &t0) == &t0
                && wcsftime(buf, 64, L"%Y-%m-%d", &t0) == 10U
                && wcscmp(buf, L"1970-01-01") == 0
                && wt_alpha != 0 && tr_up != 0
                && iswctype((wint_t)0x00E9, wt_alpha)
                && iswlower((wint_t)0x00E9)
                && towctrans((wint_t)0x00E9, tr_up) == (wint_t)0x00C9
                && towlower((wint_t)0x00C9) == (wint_t)0x00E9
                && iswdigit(L'9') && !iswalpha(L'9')
            ) {
                sub3_ok = true;
            }
        }
        free(buf);
        if (!sub3_ok) {
            goto restore_locale;
        }
    }

    /* 4. Wide stdio (fwide, byte-vs-wide orientation, fputws, fputwc, fgetwc, ungetwc, fgetws) */
    (void)snprintf(path, sizeof(path), "%s/wc_%ld.txt", scratch_dir, (long)getpid());
    fp = fopen(path, "w+");
    if (fp == NULL) {
        goto restore_locale;
    }
    {
        wchar_t line[16];
        const wchar_t wmsg[] = {L'H', (wchar_t)0x20AC, L'\n', L'\0'};
        FILE *ro_fp;
        FILE *ro_wide_fp;

        if (
            fputws(L"", fp) < 0
            || fwide(fp, 0) <= 0
            || fputws(wmsg, fp) < 0
            || fflush(fp) != 0
        ) {
            goto close_fp;
        }
        rewind(fp);
        wint_t first = fgetwc(fp);

        if (
            first != L'H'
            || ungetwc(first, fp) != L'H'
            || fgetws(line, 16, fp) != line
            || wcscmp(line, wmsg) != 0
        ) {
            goto close_fp;
        }
        /* Regression: byte-oriented stream keeps orient < 0; read-only wide stream rejects fputws */
        ro_fp = fopen(path, "r");
        if (ro_fp == NULL) {
            goto close_fp;
        }
        if (
            fgetc(ro_fp) != 'H'
            || fwide(ro_fp, 0) >= 0
            || fwide(ro_fp, 1) >= 0
        ) {
            (void)fclose(ro_fp);
            goto close_fp;
        }
        (void)fclose(ro_fp);
        ro_wide_fp = fopen(path, "r");
        if (ro_wide_fp == NULL) {
            goto close_fp;
        }
        if (fputws(L"x", ro_wide_fp) != -1) {
            (void)fclose(ro_wide_fp);
            goto close_fp;
        }
        (void)fclose(ro_wide_fp);
    }
    ok = true;

close_fp:
    (void)fclose(fp);
    (void)unlink(path);

restore_locale:
    (void)setlocale(LC_ALL, "C");
    return ok;
}

static __attribute__((noinline)) bool workload_iconv_sub(void)
{
    iconv_t cd;
    const char utf8[] = "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    char u16[32];
    char back[32];
    char l9[16];
    char *in;
    char *out;
    size_t inleft;
    size_t outleft;

    /* Invalid encoding -> (iconv_t)-1, EINVAL */
    errno = 0;
    if (iconv_open("MICROS-NO-SUCH-ENC", "UTF-8") != (iconv_t)-1 || errno != EINVAL) {
        return false;
    }

    /* UTF-8 -> UTF-16LE -> UTF-8 round-trip including 4-byte surrogate pair */
    cd = iconv_open("UTF-16LE", "UTF-8");
    if (cd == (iconv_t)-1) {
        return false;
    }
    in = (char *)utf8;
    inleft = sizeof(utf8) - 1U;
    out = u16;
    outleft = sizeof(u16);
    if (iconv(cd, &in, &inleft, &out, &outleft) == (size_t)-1 || inleft != 0U
        || (size_t)(out - u16) != 10U || iconv_close(cd) != 0) {
        return false;
    }

    cd = iconv_open("UTF-8", "UTF-16LE");
    if (cd == (iconv_t)-1) {
        return false;
    }
    in = u16;
    inleft = 10U;
    out = back;
    outleft = sizeof(back);
    if (iconv(cd, &in, &inleft, &out, &outleft) == (size_t)-1 || inleft != 0U
        || (size_t)(out - back) != sizeof(utf8) - 1U
        || memcmp(back, utf8, sizeof(utf8) - 1U) != 0 || iconv_close(cd) != 0) {
        return false;
    }

    /* UTF-8 -> ISO-8859-15 (Euro 0xA4) */
    cd = iconv_open("ISO-8859-15", "UTF-8");
    if (cd == (iconv_t)-1) {
        return false;
    }
    in = (char *)"\xE2\x82\xAC";
    inleft = 3U;
    out = l9;
    outleft = sizeof(l9);
    if (iconv(cd, &in, &inleft, &out, &outleft) == (size_t)-1
        || (size_t)(out - l9) != 1U || (unsigned char)l9[0] != 0xA4U || iconv_close(cd) != 0) {
        return false;
    }

    /* Error contracts: EILSEQ (unrepresentable), E2BIG (short output), EINVAL (truncated) */
    cd = iconv_open("ASCII", "UTF-8");
    if (cd == (iconv_t)-1) {
        return false;
    }
    in = (char *)"a\xE2\x82\xAC";
    inleft = 4U;
    out = l9;
    outleft = sizeof(l9);
    errno = 0;
    if (iconv(cd, &in, &inleft, &out, &outleft) != (size_t)-1 || errno != EILSEQ
        || (size_t)(out - l9) != 1U || inleft != 3U || iconv_close(cd) != 0) {
        return false;
    }

    cd = iconv_open("UTF-8", "UTF-8");
    if (cd == (iconv_t)-1) {
        return false;
    }
    in = (char *)"a\xE2\x82\xAC";
    inleft = 4U;
    out = l9;
    outleft = 2U;
    errno = 0;
    if (iconv(cd, &in, &inleft, &out, &outleft) != (size_t)-1 || errno != E2BIG
        || (size_t)(out - l9) != 1U || inleft != 3U) {
        (void)iconv_close(cd);
        return false;
    }
    in = (char *)"\xE2\x82";
    inleft = 2U;
    out = l9;
    outleft = sizeof(l9);
    errno = 0;
    if (iconv(cd, &in, &inleft, &out, &outleft) != (size_t)-1 || errno != EINVAL
        || iconv_close(cd) != 0) {
        return false;
    }
    /* Empty codeset maps to active locale codeset */
    cd = iconv_open("", "");
    if (cd == (iconv_t)-1 || iconv_close(cd) != 0) {
        return false;
    }
    return true;
}

static __attribute__((noinline)) bool workload_statvfs_and_priority_sub(const char *scratch_dir)
{
    struct statvfs sv;
    unsigned long root_frsize;
    fsblkcnt_t root_blocks;
    unsigned long root_namemax;
    char path[128];
    int fd;
    int p1[2] = {-1, -1};
    int p2[2] = {-1, -1};
    int base_n;
    int exp_n1;
    int exp_n2;
    pid_t pid;
    bool ok = false;

    if (
        statvfs(scratch_dir, &sv) != 0
        || sv.f_bsize == 0
        || sv.f_frsize == 0
        || sv.f_blocks == 0
        || sv.f_bfree > sv.f_blocks
        || sv.f_namemax == 0
    ) {
        return false;
    }
    root_frsize = sv.f_frsize;
    root_blocks = sv.f_blocks;
    root_namemax = sv.f_namemax;
    errno = 0;
    if (statvfs("/nonexistent_statvfs_probe_xyz", &sv) != -1 || errno != ENOENT) {
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/sv_%ld.dat", scratch_dir, (long)getpid());
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return false;
    }
    if (
        fstatvfs(fd, &sv) != 0
        || sv.f_frsize != root_frsize
        || sv.f_blocks != root_blocks
        || sv.f_namemax != root_namemax
    ) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    (void)close(fd);
    (void)unlink(path);

    errno = 0;
    base_n = getpriority(PRIO_PROCESS, 0);
    if (errno != 0 || base_n < -20 || base_n > 19) {
        return false;
    }
    errno = 0;
    if (getpriority(PRIO_PROCESS, (id_t)999999) != -1 || errno != ESRCH) {
        return false;
    }
    exp_n1 = base_n + 5 > 19 ? 19 : base_n + 5;
    exp_n2 = exp_n1 + 3 > 19 ? 19 : exp_n1 + 3;
    if (pipe(p1) != 0 || pipe(p2) != 0) {
        if (p1[0] >= 0) { (void)close(p1[0]); (void)close(p1[1]); }
        return false;
    }
    pid = fork();
    if (pid < 0) {
        (void)close(p1[0]); (void)close(p1[1]);
        (void)close(p2[0]); (void)close(p2[1]);
        return false;
    }
    if (pid == 0) {
        char b = 'R';
        int n1;
        int n2;

        (void)close(p1[0]);
        (void)close(p2[1]);
        errno = 0;
        n1 = nice(5);
        if (errno != 0 || n1 != exp_n1) _exit(11);
        errno = 0;
        if (getpriority(PRIO_PROCESS, 0) != exp_n1 || errno != 0) _exit(12);
        if (write(p1[1], &b, 1) != 1) _exit(13);
        (void)close(p1[1]);
        if (read(p2[0], &b, 1) != 1) _exit(14);
        (void)close(p2[0]);
        errno = 0;
        n2 = getpriority(PRIO_PROCESS, 0);
        if (errno != 0 || n2 != exp_n2) _exit(15);
        _exit(0);
    }
    (void)close(p1[1]);
    (void)close(p2[0]);
    {
        char b = 0;
        int st = 0;

        if (read(p1[0], &b, 1) == 1 && b == 'R') {
            errno = 0;
            if (
                getpriority(PRIO_PROCESS, (id_t)pid) == exp_n1
                && errno == 0
                && setpriority(PRIO_PROCESS, (id_t)pid, exp_n2) == 0
                && getpriority(PRIO_PROCESS, (id_t)pid) == exp_n2
                && errno == 0
                && write(p2[1], &b, 1) == 1
            ) {
                ok = true;
            }
        }
        (void)close(p1[0]);
        (void)close(p2[1]);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            ok = false;
        }
    }
    return ok;
}

/* ---------- Workload 11: Optional System Option Groups (SIO, ML/MLR, CPT/TCT, SPN) ---------- */

struct tct_worker_ctx {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int ready;
    int stop;
};

static void *tct_worker_entry(void *arg)
{
    struct tct_worker_ctx *ctx = (struct tct_worker_ctx *)arg;
    volatile uint64_t spin = 0;

    for (uint64_t i = 0; i < 200000U; ++i) {
        spin += i;
    }
    (void)spin;
    (void)pthread_mutex_lock(&ctx->mu);
    ctx->ready = 1;
    (void)pthread_cond_signal(&ctx->cv);
    while (!ctx->stop) {
        (void)pthread_cond_wait(&ctx->cv, &ctx->mu);
    }
    (void)pthread_mutex_unlock(&ctx->mu);
    return NULL;
}

static bool workload_sio_sub(const char *scratch_dir)
{
    char path[128];
    int fd;
    int fl;
    int pfd[2];
    char rbuf[16];
    struct aiocb cb;
    const struct aiocb *list[1];
    struct timespec ts = {.tv_sec = 2, .tv_nsec = 0};

    if (snprintf(path, sizeof(path), "%s/conformance_sio.dat", scratch_dir) <= 0) {
        return false;
    }
    (void)unlink(path);

    /* 1. O_DSYNC | O_RSYNC roundtrip + fdatasync() + F_GETFL preservation across F_SETFL. */
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_DSYNC | O_RSYNC, 0644);
    if (fd < 0) {
        return false;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & O_DSYNC) == 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & (O_DSYNC | O_NONBLOCK)) != (O_DSYNC | O_NONBLOCK)) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    if (write_full_fd(fd, "sio-data", 8) != 0 || fdatasync(fd) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    if (lseek(fd, 0, SEEK_SET) != 0 || read_full_fd(fd, rbuf, 8) != 0
        || memcmp(rbuf, "sio-data", 8) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    if (pwrite(fd, "pwr-sync", 8, 0) != 8 || pread(fd, rbuf, 8, 0) != 8
        || memcmp(rbuf, "pwr-sync", 8) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    /* aio_fsync(O_DSYNC) */
    memset(&cb, 0, sizeof(cb));
    cb.aio_fildes = fd;
    cb.aio_sigevent.sigev_notify = SIGEV_NONE;
    list[0] = &cb;
    if (aio_fsync(O_DSYNC, &cb) != 0 || aio_suspend(list, 1, &ts) != 0
        || aio_error(&cb) != 0 || aio_return(&cb) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    (void)close(fd);

    /* 2. O_SYNC open + F_GETFL check + fdatasync on pipe (EINVAL) and bad fd (EBADF). */
    fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0) {
        (void)unlink(path);
        return false;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & O_SYNC) != O_SYNC || fdatasync(fd) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return false;
    }
    (void)close(fd);
    (void)unlink(path);

    if (pipe(pfd) != 0) {
        return false;
    }
    errno = 0;
    if (fdatasync(pfd[0]) != -1 || errno != EINVAL) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return false;
    }
    (void)close(pfd[0]);
    (void)close(pfd[1]);
    errno = 0;
    if (fdatasync(999) != -1 || errno != EBADF) {
        return false;
    }
    return true;
}

static bool workload_mlock_sub(const char *self_path, const char *scratch_dir)
{
    static char mf_path[128];
    unsigned char *buf;
    unsigned char stack_buf[64];
    struct rusage ru0;
    struct rusage ru1;

    buf = (unsigned char *)mmap(
        NULL, 2U * 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (buf == MAP_FAILED) {
        return false;
    }
    /* Lock lazy anonymous mmap (including unaligned subrange) -> pages are resident immediately! */
    if (mlock(buf, 2U * 4096U) != 0 || mlock(buf + 17, 64U) != 0) {
        (void)munmap(buf, 2U * 4096U);
        return false;
    }
    if (getrusage(RUSAGE_SELF, &ru0) != 0) {
        (void)munmap(buf, 2U * 4096U);
        return false;
    }
    buf[0] = 0x5a;
    buf[4096] = 0xa5;
    if (getrusage(RUSAGE_SELF, &ru1) != 0) {
        (void)munmap(buf, 2U * 4096U);
        return false;
    }
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
    if (ru1.ru_minflt != ru0.ru_minflt) {
        (void)munmap(buf, 2U * 4096U);
        return false;
    }
#endif
    if (munlock(buf, 2U * 4096U) != 0 || munmap(buf, 2U * 4096U) != 0) {
        return false;
    }

    /* Stack range (dynamic stack + initial argv static stack 0x7ffff000) mlock/munlock. */
    memset(stack_buf, 0x33, sizeof(stack_buf));
    if (mlock(stack_buf, sizeof(stack_buf)) != 0 || munlock(stack_buf, sizeof(stack_buf)) != 0) {
        return false;
    }
    if (self_path != NULL && self_path[0] != '\0') {
        size_t slen = strlen(self_path);

        if (mlock(self_path, slen) != 0 || munlock(self_path, slen) != 0) {
            return false;
        }
    }
    if (mlock(stack_buf, 0U) != 0 || munlock(stack_buf, 0U) != 0) {
        return false;
    }
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
    errno = 0;
    if (mlock(NULL, 4096U) != -1 || errno != ENOMEM) {
        return false;
    }
    errno = 0;
    if (mlockall(0) != -1 || errno != EINVAL) {
        return false;
    }
    errno = 0;
    if (mlockall(0x100) != -1 || errno != EINVAL) {
        return false;
    }
#endif

    /* mlockall(MCL_CURRENT | MCL_FUTURE) + anonymous & file-backed (MAP_PRIVATE + MAP_SHARED)
     * mmaps preserve real file bytes while locking both file and tail pages! */
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == 0) {
        unsigned char *fut = (unsigned char *)mmap(
            NULL, 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
        );
        int mfd;
        char verify[16];

        if (fut == MAP_FAILED) {
            (void)munlockall();
            return false;
        }
        (void)getrusage(RUSAGE_SELF, &ru0);
        fut[0] = 0x77;
        (void)getrusage(RUSAGE_SELF, &ru1);
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
        if (ru1.ru_minflt != ru0.ru_minflt) {
            (void)munmap(fut, 4096U);
            (void)munlockall();
            return false;
        }
#endif
        if (munmap(fut, 4096U) != 0) {
            (void)munlockall();
            return false;
        }
        if (snprintf(mf_path, sizeof(mf_path), "%s/conformance_mcl.dat", scratch_dir) <= 0) {
            (void)munlockall();
            return false;
        }
        (void)unlink(mf_path);
        mfd = open(mf_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (mfd < 0 || write_full_fd(mfd, "mcl-file10", 10) != 0
            || ftruncate(mfd, 4096 + 10) != 0) {
            if (mfd >= 0) (void)close(mfd);
            (void)unlink(mf_path);
            (void)munlockall();
            return false;
        }
        {
            unsigned char *fp = (unsigned char *)mmap(
                NULL, 2U * 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE, mfd, 0
            );
            unsigned char *fs = (unsigned char *)mmap(
                NULL, 4096U, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0
            );

            if (fp == MAP_FAILED || fs == MAP_FAILED) {
                if (fp != MAP_FAILED) (void)munmap(fp, 2U * 4096U);
                if (fs != MAP_FAILED) (void)munmap(fs, 4096U);
                (void)close(mfd);
                (void)unlink(mf_path);
                (void)munlockall();
                return false;
            }
            if (memcmp(fp, "mcl-file10", 10) != 0 || memcmp(fs, "mcl-file10", 10) != 0) {
                (void)munmap(fp, 2U * 4096U);
                (void)munmap(fs, 4096U);
                (void)close(mfd);
                (void)unlink(mf_path);
                (void)munlockall();
                return false;
            }
            (void)getrusage(RUSAGE_SELF, &ru0);
            fp[4096] = 0x42; /* Tail page beyond file_size must already be resident! */
            (void)getrusage(RUSAGE_SELF, &ru1);
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
            if (ru1.ru_minflt != ru0.ru_minflt) {
                (void)munmap(fp, 2U * 4096U);
                (void)munmap(fs, 4096U);
                (void)close(mfd);
                (void)unlink(mf_path);
                (void)munlockall();
                return false;
            }
#endif
            if (munmap(fp, 2U * 4096U) != 0 || munmap(fs, 4096U) != 0) {
                (void)close(mfd);
                (void)unlink(mf_path);
                (void)munlockall();
                return false;
            }
        }
        /* Ensure MAP_SHARED unmap did not corrupt backing file with zeroes. */
        if (pread(mfd, verify, 10, 0) != 10 || memcmp(verify, "mcl-file10", 10) != 0) {
            (void)close(mfd);
            (void)unlink(mf_path);
            (void)munlockall();
            return false;
        }
        (void)close(mfd);
        (void)unlink(mf_path);
        if (munlockall() != 0) {
            return false;
        }
    } else {
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
        return false;
#else
        if (errno != ENOMEM && errno != EPERM) {
            return false;
        }
#endif
    }
    return true;
}

static bool workload_cpt_tct_sub(void)
{
    clockid_t c0 = 0;
    clockid_t c1 = 0;
    clockid_t cc = 0;
    clockid_t tc_self = 0;
    clockid_t tc_w = 0;
    struct timespec res = {0, 0};
    struct timespec t0 = {0, 0};
    struct timespec t1 = {0, 0};
    volatile uint64_t spin = 0;
    int pfd[2];
    pid_t child;
    struct tct_worker_ctx wctx;
    pthread_t wtid;

    /* 1. Process CPU-time clock (CPT): self (pid=0 and pid=getpid()), resolution, monotonicity. */
    if (clock_getcpuclockid(0, &c0) != 0 || clock_getcpuclockid(getpid(), &c1) != 0) {
        return false;
    }
    if (clock_getres(c0, &res) != 0 || res.tv_sec < 0 || res.tv_nsec <= 0) {
        return false;
    }
    if (clock_gettime(c0, &t0) != 0) {
        return false;
    }
    for (uint64_t i = 0; i < 100000U; ++i) {
        spin += i;
    }
    (void)spin;
    if (clock_gettime(c1, &t1) != 0) {
        return false;
    }
    if (t1.tv_sec < t0.tv_sec || (t1.tv_sec == t0.tv_sec && t1.tv_nsec < t0.tv_nsec)) {
        return false;
    }
    if (clock_getcpuclockid(999999, &cc) != ESRCH) {
        return false;
    }

    /* 2. Live child process CPU clock, then invalidation after child exits and is waited. */
    if (pipe(pfd) != 0) {
        return false;
    }
    child = fork();
    if (child < 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return false;
    }
    if (child == 0) {
        char go = 0;

        (void)close(pfd[1]);
        (void)read(pfd[0], &go, 1);
        (void)close(pfd[0]);
        _exit(0);
    }
    (void)close(pfd[0]);
    if (clock_getcpuclockid(child, &cc) != 0 || clock_gettime(cc, &t0) != 0) {
        char go = 'G';
        (void)write(pfd[1], &go, 1);
        (void)close(pfd[1]);
        (void)waitpid(child, NULL, 0);
        return false;
    }
    {
        char go = 'G';
        int st = 0;

        (void)write(pfd[1], &go, 1);
        (void)close(pfd[1]);
        while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
    }
    if (clock_getcpuclockid(child, &cc) != ESRCH) {
        return false;
    }
    errno = 0;
    if (clock_gettime(cc, &t0) != -1 || errno != EINVAL) {
        return false;
    }

    /* 3. Thread CPU-time clock (TCT): self + live worker thread + timer_create on CPU clock. */
    if (pthread_getcpuclockid(pthread_self(), &tc_self) != 0
        || clock_getres(tc_self, &res) != 0
        || clock_gettime(tc_self, &t0) != 0) {
        return false;
    }
    memset(&wctx, 0, sizeof(wctx));
    (void)pthread_mutex_init(&wctx.mu, NULL);
    (void)pthread_cond_init(&wctx.cv, NULL);
    if (pthread_create(&wtid, NULL, tct_worker_entry, &wctx) != 0) {
        (void)pthread_cond_destroy(&wctx.cv);
        (void)pthread_mutex_destroy(&wctx.mu);
        return false;
    }
    (void)pthread_mutex_lock(&wctx.mu);
    while (!wctx.ready) {
        (void)pthread_cond_wait(&wctx.cv, &wctx.mu);
    }
    (void)pthread_mutex_unlock(&wctx.mu);
    if (pthread_getcpuclockid(wtid, &tc_w) != 0 || clock_gettime(tc_w, &t1) != 0) {
        (void)pthread_mutex_lock(&wctx.mu);
        wctx.stop = 1;
        (void)pthread_cond_signal(&wctx.cv);
        (void)pthread_mutex_unlock(&wctx.mu);
        (void)pthread_join(wtid, NULL);
        (void)pthread_cond_destroy(&wctx.cv);
        (void)pthread_mutex_destroy(&wctx.mu);
        return false;
    }
    (void)pthread_mutex_lock(&wctx.mu);
    wctx.stop = 1;
    (void)pthread_cond_signal(&wctx.cv);
    (void)pthread_mutex_unlock(&wctx.mu);
    if (pthread_join(wtid, NULL) != 0) {
        return false;
    }
    (void)pthread_cond_destroy(&wctx.cv);
    (void)pthread_mutex_destroy(&wctx.mu);
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
    errno = 0;
    if (clock_gettime(tc_w, &t1) != -1 || errno != EINVAL) {
        return false;
    }
#endif
    {
        struct sigevent sev;
        timer_t tid;
        struct itimerspec its = {
            .it_interval = {0, 0},
            .it_value = {.tv_sec = 10, .tv_nsec = 0},
        };
        struct itimerspec cur = {{0, 0}, {0, 0}};

        memset(&sev, 0, sizeof(sev));
        sev.sigev_notify = SIGEV_NONE;
        if (timer_create(CLOCK_PROCESS_CPUTIME_ID, &sev, &tid) != 0) {
            return false;
        }
        if (timer_settime(tid, 0, &its, NULL) != 0 || timer_gettime(tid, &cur) != 0
            || cur.it_value.tv_sec == 0 || timer_getoverrun(tid) != 0) {
            (void)timer_delete(tid);
            return false;
        }
        if (timer_delete(tid) != 0) {
            return false;
        }
        /* Default sevp == NULL on CLOCK_PROCESS_CPUTIME_ID also succeeds cleanly. */
        if (timer_create(CLOCK_PROCESS_CPUTIME_ID, NULL, &tid) != 0
            || timer_delete(tid) != 0) {
            return false;
        }
    }
    return true;
}

static void spn_dummy_handler(int sig)
{
    (void)sig;
}

static void spn_dummy_siginfo_handler(int sig, siginfo_t *info, void *ucontext)
{
    (void)sig;
    (void)info;
    (void)ucontext;
}

static int run_spawn_child_helper(int argc, char **argv)
{
    static char cwd[256];
    const char *mode = argv[2];

    if (strcmp(mode, "basic") == 0) {
        int close_fd = argc > 3 ? atoi(argv[3]) : -1;
        int keep_fd = argc > 4 ? atoi(argv[4]) : -1;
        char inbuf[16];
        struct sigaction sa;
        sigset_t mask;
        const char *env_val = getenv("SPAWN_ENV_KEY");
        int keep_flags;

        memset(inbuf, 0, sizeof(inbuf));
        if (read_full_fd(STDIN_FILENO, inbuf, 8) != 0 || memcmp(inbuf, "spawn-in", 8) != 0) {
            return 10;
        }
        if (close_fd >= 0 && (fcntl(close_fd, F_GETFD) != -1 || errno != EBADF)) {
            return 11;
        }
        keep_flags = keep_fd >= 0 ? fcntl(keep_fd, F_GETFD) : -1;
        if (keep_flags < 0 || (keep_flags & FD_CLOEXEC) != 0) {
            return 12;
        }
        if (getpgrp() != getpid()) {
            return 13;
        }
        if (sigaction(SIGUSR1, NULL, &sa) != 0 || sa.sa_handler != SIG_DFL) {
            return 14;
        }
        if (sigaction(SIGALRM, NULL, &sa) != 0 || sa.sa_handler != SIG_DFL
            || (sa.sa_flags & SA_SIGINFO) != 0) {
            return 18;
        }
        if (sigaction(SIGPIPE, NULL, &sa) != 0 || sa.sa_handler != SIG_DFL
            || (sa.sa_flags & SA_SIGINFO) != 0) {
            return 19;
        }
        if (sigprocmask(SIG_SETMASK, NULL, &mask) != 0 || sigismember(&mask, SIGUSR2) != 1) {
            return 15;
        }
        if (env_val == NULL || strcmp(env_val, "spn_ok") != 0) {
            return 16;
        }
        if (getcwd(cwd, sizeof(cwd)) == NULL) {
            return 17;
        }
        (void)printf("BASIC_OK cwd=%s\n", cwd);
        (void)fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "setsid") == 0) {
        if (getsid(0) != getpid()) {
            return 20;
        }
        if (getcwd(cwd, sizeof(cwd)) == NULL) {
            return 21;
        }
        (void)printf("SETSID_OK cwd=%s\n", cwd);
        (void)fflush(stdout);
        return 0;
    }
    return 99;
}

static bool workload_spawn_sub(const char *self_path, const char *scratch_dir)
{
    static char in_path[128];
    static char sub_dir[128];
    static char outbuf[256];
    char close_fd_str[16];
    char keep_fd_str[16];
    int outpipe[2];
    int close_fd;
    int in_fd;
    int st = 0;
    pid_t child = -1;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    sigset_t sd;
    sigset_t sm;
    struct sigaction ign;
    struct sigaction old_usr1;
    struct sigaction caught;
    struct sigaction old_alrm;
    struct sigaction caught_si;
    struct sigaction old_pipe;
    char *child_env[2] = {"SPAWN_ENV_KEY=spn_ok", NULL};

    if (self_path == NULL || self_path[0] != '/') {
        return true;
    }
    if (snprintf(in_path, sizeof(in_path), "%s/conformance_spn_in.txt", scratch_dir) <= 0
        || snprintf(sub_dir, sizeof(sub_dir), "%s/conformance_spn_dir", scratch_dir) <= 0) {
        return false;
    }
    (void)unlink(in_path);
    (void)rmdir(sub_dir);
    if (mkdir(sub_dir, 0755) != 0) {
        return false;
    }
    in_fd = open(in_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (in_fd < 0 || write_full_fd(in_fd, "spawn-in", 8) != 0) {
        if (in_fd >= 0) (void)close(in_fd);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }
    (void)close(in_fd);

    if (pipe(outpipe) != 0) {
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }
    /* Set FD_CLOEXEC on outpipe[1] so adddup2(outpipe[1], outpipe[1]) proves FD_CLOEXEC clearing! */
    if (fcntl(outpipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        (void)close(outpipe[0]);
        (void)close(outpipe[1]);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }
    close_fd = open(in_path, O_RDONLY);
    if (close_fd < 0) {
        (void)close(outpipe[0]);
        (void)close(outpipe[1]);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }

    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign.sa_mask);
    memset(&caught, 0, sizeof(caught));
    caught.sa_handler = spn_dummy_handler;
    (void)sigemptyset(&caught.sa_mask);
    memset(&caught_si, 0, sizeof(caught_si));
    caught_si.sa_sigaction = spn_dummy_siginfo_handler;
    caught_si.sa_flags = SA_SIGINFO;
    (void)sigemptyset(&caught_si.sa_mask);
    if (
        sigaction(SIGUSR1, &ign, &old_usr1) != 0
        || sigaction(SIGALRM, &caught, &old_alrm) != 0
        || sigaction(SIGPIPE, &caught_si, &old_pipe) != 0
    ) {
        (void)close(close_fd);
        (void)close(outpipe[0]);
        (void)close(outpipe[1]);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }

    (void)sigemptyset(&sd);
    (void)sigaddset(&sd, SIGUSR1);
    (void)sigemptyset(&sm);
    (void)sigaddset(&sm, SIGUSR2);
    if (
        posix_spawnattr_init(&attr) != 0
        || posix_spawnattr_setflags(
            &attr,
            (short)(POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF
                | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_RESETIDS)
        ) != 0
        || posix_spawnattr_setpgroup(&attr, 0) != 0
        || posix_spawnattr_setsigdefault(&attr, &sd) != 0
        || posix_spawnattr_setsigmask(&attr, &sm) != 0
    ) {
        (void)sigaction(SIGUSR1, &old_usr1, NULL);
        (void)sigaction(SIGALRM, &old_alrm, NULL);
        (void)sigaction(SIGPIPE, &old_pipe, NULL);
        (void)close(close_fd);
        (void)close(outpipe[0]);
        (void)close(outpipe[1]);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }

    if (
        posix_spawn_file_actions_init(&fa) != 0
        || posix_spawn_file_actions_adddup2(&fa, outpipe[1], outpipe[1]) != 0
        || posix_spawn_file_actions_adddup2(&fa, outpipe[1], STDOUT_FILENO) != 0
        || posix_spawn_file_actions_addclose(&fa, outpipe[0]) != 0
        || posix_spawn_file_actions_addclose(&fa, close_fd) != 0
        || posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, in_path, O_RDONLY, 0) != 0
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
        || posix_spawn_file_actions_addchdir(&fa, sub_dir) != 0
#endif
    ) {
        (void)posix_spawn_file_actions_destroy(&fa);
        (void)posix_spawnattr_destroy(&attr);
        (void)sigaction(SIGUSR1, &old_usr1, NULL);
        (void)sigaction(SIGALRM, &old_alrm, NULL);
        (void)sigaction(SIGPIPE, &old_pipe, NULL);
        (void)close(close_fd);
        (void)close(outpipe[0]);
        (void)close(outpipe[1]);
        (void)unlink(in_path);
        (void)rmdir(sub_dir);
        return false;
    }
    (void)snprintf(close_fd_str, sizeof(close_fd_str), "%d", close_fd);
    (void)snprintf(keep_fd_str, sizeof(keep_fd_str), "%d", outpipe[1]);
    {
        char *child_argv[6] = {
            (char *)self_path, "--spawn-child", "basic", close_fd_str, keep_fd_str, NULL
        };
        int rc = posix_spawn(&child, self_path, &fa, &attr, child_argv, child_env);

        (void)posix_spawn_file_actions_destroy(&fa);
        (void)posix_spawnattr_destroy(&attr);
        (void)sigaction(SIGUSR1, &old_usr1, NULL);
        (void)sigaction(SIGALRM, &old_alrm, NULL);
        (void)sigaction(SIGPIPE, &old_pipe, NULL);
        (void)close(close_fd);
        (void)close(outpipe[1]);
        if (rc != 0 || child <= 0) {
            (void)close(outpipe[0]);
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
        memset(outbuf, 0, sizeof(outbuf));
        size_t got = 0;

        while (got + 1U < sizeof(outbuf)) {
            ssize_t n = read(outpipe[0], outbuf + got, sizeof(outbuf) - 1U - got);

            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            got += (size_t)n;
        }
        (void)close(outpipe[0]);
        while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || strncmp(outbuf, "BASIC_OK cwd=", 13) != 0) {
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
        if (strstr(outbuf, "conformance_spn_dir") == NULL) {
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
#endif
    }

    /* Test 2: posix_spawnp via PATH + Issue 8 POSIX_SPAWN_SETSID + addfchdir. */
#if defined(_POSIX_VERSION) && (_POSIX_VERSION >= 202405L)
    {
        static char self_dir[128];
        static char saved_path[128];
        const char *slash = strrchr(self_path, '/');
        const char *self_base = slash + 1;
        const char *old_path = getenv("PATH");
        int dfd = open(sub_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        int sp_pipe[2];

        saved_path[0] = '\0';
        if (old_path != NULL) {
            (void)snprintf(saved_path, sizeof(saved_path), "%s", old_path);
        }
        if (slash == NULL || (size_t)(slash - self_path) >= sizeof(self_dir)
            || dfd < 0 || pipe(sp_pipe) != 0) {
            if (dfd >= 0) (void)close(dfd);
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
        size_t dlen = (size_t)(slash - self_path);

        if (dlen == 0U) {
            self_dir[0] = '/';
            self_dir[1] = '\0';
        } else {
            memcpy(self_dir, self_path, dlen);
            self_dir[dlen] = '\0';
        }
        (void)setenv("PATH", self_dir, 1);
        if (
            posix_spawnattr_init(&attr) != 0
            || posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID) != 0
            || posix_spawn_file_actions_init(&fa) != 0
            || posix_spawn_file_actions_adddup2(&fa, sp_pipe[1], STDOUT_FILENO) != 0
            || posix_spawn_file_actions_addclose(&fa, sp_pipe[0]) != 0
            || posix_spawn_file_actions_addclose(&fa, sp_pipe[1]) != 0
            || posix_spawn_file_actions_addfchdir(&fa, dfd) != 0
        ) {
            (void)posix_spawn_file_actions_destroy(&fa);
            (void)posix_spawnattr_destroy(&attr);
            (void)close(dfd);
            (void)close(sp_pipe[0]);
            (void)close(sp_pipe[1]);
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
        char *sp_argv[4] = {(char *)self_base, "--spawn-child", "setsid", NULL};
        int rc = posix_spawnp(&child, self_base, &fa, &attr, sp_argv, child_env);

        if (saved_path[0] != '\0') {
            (void)setenv("PATH", saved_path, 1);
        } else {
            (void)unsetenv("PATH");
        }
        (void)posix_spawn_file_actions_destroy(&fa);
        (void)posix_spawnattr_destroy(&attr);
        (void)close(dfd);
        (void)close(sp_pipe[1]);
        if (rc != 0 || child <= 0) {
            (void)close(sp_pipe[0]);
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
        memset(outbuf, 0, sizeof(outbuf));
        size_t got = 0;

        while (got + 1U < sizeof(outbuf)) {
            ssize_t n = read(sp_pipe[0], outbuf + got, sizeof(outbuf) - 1U - got);

            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            got += (size_t)n;
        }
        (void)close(sp_pipe[0]);
        while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0
            || strstr(outbuf, "SETSID_OK cwd=") == NULL
            || strstr(outbuf, "conformance_spn_dir") == NULL) {
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
    }
#endif

    /* Test 3: Synchronous error propagation for missing binary (no leaked zombie). */
    {
        char *bad_argv[2] = {"/nonexistent/micros_spawn_missing", NULL};
        int rc = posix_spawn(&child, "/nonexistent/micros_spawn_missing", NULL, NULL, bad_argv, NULL);

        if (rc != ENOENT) {
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
        if (waitpid(-1, &st, WNOHANG) > 0) {
            (void)unlink(in_path);
            (void)rmdir(sub_dir);
            return false;
        }
    }

    (void)unlink(in_path);
    (void)rmdir(sub_dir);
    return true;
}

/* ---------- Workload 12: XSI Core (SysV IPC, ftw/nftw, syslog, utmpx) ---------- */

union xsi_semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

struct xsi_msgbuf {
    long mtype;
    char mtext[32];
};

static int g_nftw_files;
static int g_nftw_dp;
static int g_nftw_sl;
static int g_nftw_sln;
static int g_nftw_order_ok;
static int g_nftw_leaf_seen;
static int g_nftw_chdir_ok;
static int g_ftw_count;

static int xsi_nftw_depth_cb(
    const char *fpath,
    const struct stat *sb,
    int typeflag,
    struct FTW *ftwbuf
)
{
    const char *base = fpath + ftwbuf->base;

    (void)sb;
    if (typeflag == FTW_F) {
        ++g_nftw_files;
        if (strcmp(base, "leaf.txt") == 0 && ftwbuf->level == 2) {
            g_nftw_leaf_seen = 1;
        }
    } else if (typeflag == FTW_DP) {
        ++g_nftw_dp;
        if (strcmp(base, "sub") == 0 && g_nftw_leaf_seen) {
            g_nftw_order_ok = 1;
        }
    } else if (typeflag == FTW_SL) {
        ++g_nftw_sl;
    } else if (typeflag == FTW_SLN) {
        ++g_nftw_sln;
    }
    return 0;
}

static int xsi_nftw_chdir_cb(
    const char *fpath,
    const struct stat *sb,
    int typeflag,
    struct FTW *ftwbuf
)
{
    static char cb_cwd[256];
    const char *base = fpath + ftwbuf->base;

    (void)sb;
    if (typeflag == FTW_F && strcmp(base, "leaf.txt") == 0) {
        if (getcwd(cb_cwd, sizeof(cb_cwd)) != NULL && strstr(cb_cwd, "sub") != NULL
            && access("leaf.txt", R_OK) == 0) {
            g_nftw_chdir_ok = 1;
        }
    }
    return 0;
}

static int xsi_ftw_cb(const char *fpath, const struct stat *sb, int typeflag)
{
    (void)fpath;
    (void)sb;
    if (typeflag == FTW_F || typeflag == FTW_D) {
        ++g_ftw_count;
    }
    return 0;
}

static bool workload_xsi_sysv_sub(const char *scratch_dir)
{
    static char key_path[128];
    int kfd;
    key_t shm_key;
    int shmid;
    char *shm_ptr;
    struct shmid_ds sds;
    int semid;
    int msqid;
    pid_t child;
    int st = 0;

    if (snprintf(key_path, sizeof(key_path), "%s/conformance_sysv.key", scratch_dir) <= 0) {
        return false;
    }
    (void)unlink(key_path);
    kfd = open(key_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (kfd < 0) {
        return false;
    }
    (void)close(kfd);

    /* 1. SysV Shared Memory: ftok + shmget + shmat + fork + IPC_STAT + deferred IPC_RMID + shmdt */
    shm_key = ftok(key_path, 'M');
    if (shm_key == (key_t)-1) {
        (void)unlink(key_path);
        return false;
    }
    shmid = shmget(shm_key, 4096U, IPC_CREAT | IPC_EXCL | 0600);
    if (shmid < 0) {
        (void)unlink(key_path);
        return false;
    }
    errno = 0;
    if (shmget(shm_key, 4096U, IPC_CREAT | IPC_EXCL | 0600) != -1 || errno != EEXIST) {
        (void)shmctl(shmid, IPC_RMID, NULL);
        (void)unlink(key_path);
        return false;
    }
    shm_ptr = (char *)shmat(shmid, NULL, 0);
    if (shm_ptr == (void *)-1) {
        (void)shmctl(shmid, IPC_RMID, NULL);
        (void)unlink(key_path);
        return false;
    }
    memcpy(shm_ptr, "sysv-shm-parent", 16);
    if (shmctl(shmid, IPC_STAT, &sds) != 0 || sds.shm_segsz < 4096U || sds.shm_nattch != 1) {
        (void)shmdt(shm_ptr);
        (void)shmctl(shmid, IPC_RMID, NULL);
        (void)unlink(key_path);
        return false;
    }
    child = fork();
    if (child < 0) {
        (void)shmdt(shm_ptr);
        (void)shmctl(shmid, IPC_RMID, NULL);
        (void)unlink(key_path);
        return false;
    }
    if (child == 0) {
        if (memcmp(shm_ptr, "sysv-shm-parent", 16) != 0) {
            _exit(2);
        }
        memcpy(shm_ptr, "sysv-shm-child!", 16);
        if (shmdt(shm_ptr) != 0) {
            _exit(3);
        }
        _exit(0);
    }
    while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || memcmp(shm_ptr, "sysv-shm-child!", 16) != 0) {
        (void)shmdt(shm_ptr);
        (void)shmctl(shmid, IPC_RMID, NULL);
        (void)unlink(key_path);
        return false;
    }
    if (shmctl(shmid, IPC_STAT, &sds) != 0 || sds.shm_nattch != 1
        || shmctl(shmid, IPC_RMID, NULL) != 0
        || memcmp(shm_ptr, "sysv-shm-child!", 16) != 0
        || shmdt(shm_ptr) != 0) {
        (void)unlink(key_path);
        return false;
    }
    (void)unlink(key_path);

    /* 2. SysV Semaphores: semget + semctl(SETVAL/GETVAL/GETALL/IPC_STAT) + cross-process SEM_UNDO */
    semid = semget(IPC_PRIVATE, 2, IPC_CREAT | 0600);
    if (semid < 0) {
        return false;
    }
    {
        union xsi_semun arg;
        unsigned short init_vals[2] = {1, 0};
        unsigned short got_vals[2] = {0, 0};
        struct semid_ds semds;

        arg.array = init_vals;
        if (semctl(semid, 0, SETALL, arg) != 0) {
            (void)semctl(semid, 0, IPC_RMID);
            return false;
        }
        arg.array = got_vals;
        if (semctl(semid, 0, GETALL, arg) != 0 || got_vals[0] != 1 || got_vals[1] != 0
            || semctl(semid, 0, GETVAL) != 1) {
            (void)semctl(semid, 0, IPC_RMID);
            return false;
        }
        arg.buf = &semds;
        if (semctl(semid, 0, IPC_STAT, arg) != 0 || semds.sem_nsems != 2) {
            (void)semctl(semid, 0, IPC_RMID);
            return false;
        }
    }
    child = fork();
    if (child < 0) {
        (void)semctl(semid, 0, IPC_RMID);
        return false;
    }
    if (child == 0) {
        struct sembuf ops[2] = {
            {.sem_num = 0, .sem_op = -1, .sem_flg = SEM_UNDO},
            {.sem_num = 1, .sem_op = 1, .sem_flg = 0},
        };
        if (semop(semid, ops, 2) != 0) {
            _exit(4);
        }
        /* Exit holding sem 0 -> SEM_UNDO must automatically restore sem 0 to 1! */
        _exit(0);
    }
    {
        struct sembuf wait_child = {.sem_num = 1, .sem_op = -1, .sem_flg = 0};
        struct sembuf try_sem0 = {.sem_num = 0, .sem_op = -1, .sem_flg = IPC_NOWAIT};

        while (semop(semid, &wait_child, 1) != 0) {
            if (errno != EINTR) {
                (void)waitpid(child, NULL, 0);
                (void)semctl(semid, 0, IPC_RMID);
                return false;
            }
        }
        while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || semop(semid, &try_sem0, 1) != 0) {
            (void)semctl(semid, 0, IPC_RMID);
            return false;
        }
    }
    if (semctl(semid, 0, IPC_RMID) != 0) {
        return false;
    }

    /* 3. SysV Message Queues: msgget + msgsnd + msgrcv (msgtyp < 0, E2BIG, MSG_NOERROR, ENOMSG) */
    msqid = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    if (msqid < 0) {
        return false;
    }
    child = fork();
    if (child < 0) {
        (void)msgctl(msqid, IPC_RMID, NULL);
        return false;
    }
    if (child == 0) {
        struct xsi_msgbuf m;

        memset(&m, 0, sizeof(m));
        m.mtype = 1;
        if (msgsnd(msqid, &m, 0, 0) != 0) _exit(9);
        m.mtype = 5;
        memcpy(m.mtext, "five", 4);
        if (msgsnd(msqid, &m, 4, 0) != 0) _exit(10);
        m.mtype = 2;
        memcpy(m.mtext, "two-msg", 7);
        if (msgsnd(msqid, &m, 7, 0) != 0) _exit(11);
        m.mtype = 9;
        memcpy(m.mtext, "nine-long", 9);
        if (msgsnd(msqid, &m, 9, 0) != 0) _exit(12);
        _exit(0);
    }
    while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        (void)msgctl(msqid, IPC_RMID, NULL);
        return false;
    }
    {
        struct msqid_ds mds;
        struct xsi_msgbuf rm;
        ssize_t n;

        if (msgctl(msqid, IPC_STAT, &mds) != 0 || mds.msg_qnum != 4) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        /* Pop type 2 while 0-byte type 1 remains (tests ring compaction with 0-byte msg). */
        memset(&rm, 0, sizeof(rm));
        n = msgrcv(msqid, &rm, sizeof(rm.mtext), 2, 0);
        if (n != 7 || rm.mtype != 2 || memcmp(rm.mtext, "two-msg", 7) != 0) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        /* msgtyp = -6 selects lowest mtype <= 6 -> 0-byte type 1! */
        memset(&rm, 0, sizeof(rm));
        n = msgrcv(msqid, &rm, sizeof(rm.mtext), -6, 0);
        if (n != 0 || rm.mtype != 1) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        errno = 0;
        if (msgrcv(msqid, &rm, 4, 9, 0) != -1 || errno != E2BIG) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        memset(&rm, 0, sizeof(rm));
        n = msgrcv(msqid, &rm, 4, 9, MSG_NOERROR);
        if (n != 4 || rm.mtype != 9 || memcmp(rm.mtext, "nine", 4) != 0) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        memset(&rm, 0, sizeof(rm));
        n = msgrcv(msqid, &rm, sizeof(rm.mtext), 0, 0);
        if (n != 4 || rm.mtype != 5 || memcmp(rm.mtext, "five", 4) != 0) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
        errno = 0;
        if (msgrcv(msqid, &rm, sizeof(rm.mtext), 0, IPC_NOWAIT) != -1 || errno != ENOMSG) {
            (void)msgctl(msqid, IPC_RMID, NULL);
            return false;
        }
    }
    if (msgctl(msqid, IPC_RMID, NULL) != 0) {
        return false;
    }
    return true;
}

static bool workload_xsi_ftw_syslog_utmpx_sub(const char *scratch_dir)
{
    static char root_dir[128];
    static char sub_dir[128];
    static char leaf_file[128];
    static char sym_good[128];
    static char sym_dead[128];
    static char missing_root[128];
    static char orig_cwd[256];
    static char after_cwd[256];
    static struct utsname uts;
    bool is_micros = (uname(&uts) == 0 && strcmp(uts.sysname, "micros") == 0);
    int fd;

    if (
        snprintf(root_dir, sizeof(root_dir), "%s/conformance_ftw", scratch_dir) <= 0
        || snprintf(sub_dir, sizeof(sub_dir), "%s/sub", root_dir) <= 0
        || snprintf(leaf_file, sizeof(leaf_file), "%s/leaf.txt", sub_dir) <= 0
        || snprintf(sym_good, sizeof(sym_good), "%s/link_leaf", sub_dir) <= 0
        || snprintf(sym_dead, sizeof(sym_dead), "%s/dead_link", sub_dir) <= 0
        || snprintf(missing_root, sizeof(missing_root), "%s/no_such_ftw_root", scratch_dir) <= 0
    ) {
        return false;
    }
    (void)unlink(sym_good);
    (void)unlink(sym_dead);
    (void)unlink(leaf_file);
    (void)rmdir(sub_dir);
    (void)rmdir(root_dir);
    /* Nonexistent root path must fail with -1 / ENOENT (never FTW_NS + 0). */
    errno = 0;
    if (nftw(missing_root, xsi_nftw_depth_cb, 2, 0) != -1 || errno != ENOENT) {
        return false;
    }
    errno = 0;
    if (ftw(missing_root, xsi_ftw_cb, 2) != -1 || errno != ENOENT) {
        return false;
    }
    if (mkdir(root_dir, 0755) != 0 || mkdir(sub_dir, 0755) != 0) {
        goto ftw_fail;
    }
    fd = open(leaf_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write_full_fd(fd, "ftw", 3) != 0) {
        if (fd >= 0) (void)close(fd);
        goto ftw_fail;
    }
    (void)close(fd);
    if (symlink("leaf.txt", sym_good) != 0 || symlink("/no/such/ftw_target", sym_dead) != 0) {
        goto ftw_fail;
    }

    /* 1. nftw(FTW_DEPTH | FTW_PHYS) + nftw(0) FTW_SLN + nftw(FTW_CHDIR, fd_limit=1) + ftw() */
    g_nftw_files = 0;
    g_nftw_dp = 0;
    g_nftw_sl = 0;
    g_nftw_sln = 0;
    g_nftw_order_ok = 0;
    g_nftw_leaf_seen = 0;
    if (nftw(root_dir, xsi_nftw_depth_cb, 2, FTW_DEPTH | FTW_PHYS) != 0
        || g_nftw_files != 1 || g_nftw_dp != 2 || g_nftw_sl != 2 || !g_nftw_order_ok) {
        goto ftw_fail;
    }
    g_nftw_files = 0;
    g_nftw_sln = 0;
    if (nftw(root_dir, xsi_nftw_depth_cb, 2, 0) != 0 || g_nftw_files != 2 || g_nftw_sln != 1) {
        goto ftw_fail;
    }
    if (getcwd(orig_cwd, sizeof(orig_cwd)) == NULL) {
        goto ftw_fail;
    }
    /* Exercise FTW_CHDIR under fd_limit=1 to verify bounded descriptor usage & cwd restoration. */
    g_nftw_chdir_ok = 0;
    if (nftw(root_dir, xsi_nftw_chdir_cb, 1, FTW_CHDIR | FTW_PHYS) != 0 || !g_nftw_chdir_ok) {
        goto ftw_fail;
    }
    if (getcwd(after_cwd, sizeof(after_cwd)) == NULL || strcmp(orig_cwd, after_cwd) != 0) {
        goto ftw_fail;
    }
    g_ftw_count = 0;
    if (ftw(root_dir, xsi_ftw_cb, 2) != 0 || g_ftw_count < 3) {
        goto ftw_fail;
    }
    (void)unlink(sym_good);
    (void)unlink(sym_dead);
    (void)unlink(leaf_file);
    (void)rmdir(sub_dir);
    (void)rmdir(root_dir);

    /* 2. syslog (<syslog.h>): openlog, setlogmask (POSIX LOG_MASK + 0 query), %m, closelog */
    {
        static char log_path[128];
        static char log_buf[512];
        int err_mask = LOG_MASK(LOG_EMERG) | LOG_MASK(LOG_ALERT)
            | LOG_MASK(LOG_CRIT) | LOG_MASK(LOG_ERR);
        int prev_mask;

        if (is_micros) {
            if (snprintf(log_path, sizeof(log_path), "%s/conformance_syslog.log", scratch_dir) <= 0) {
                return false;
            }
            (void)unlink(log_path);
            (void)setenv("MICROS_SYSLOG_PATH", log_path, 1);
        }
        openlog("conftest", LOG_PID | LOG_NDELAY, LOG_USER);
        prev_mask = setlogmask(err_mask);
        if (prev_mask == 0 || setlogmask(0) != err_mask) {
            if (prev_mask != 0) (void)setlogmask(prev_mask);
            closelog();
            if (is_micros) {
                (void)unlink(log_path);
                (void)unsetenv("MICROS_SYSLOG_PATH");
            }
            return false;
        }
        errno = ENOENT;
        syslog(LOG_INFO, "filtered-out-msg");
        errno = ENOENT;
        syslog(LOG_ERR, "kept-err=%d msg=%m", 42);
        (void)setlogmask(prev_mask);
        closelog();
        if (is_micros) {
            int lfd = open(log_path, O_RDONLY);
            ssize_t n = lfd >= 0 ? read(lfd, log_buf, sizeof(log_buf) - 1U) : -1;

            if (lfd >= 0) (void)close(lfd);
            (void)unlink(log_path);
            (void)unsetenv("MICROS_SYSLOG_PATH");
            if (n <= 0) {
                return false;
            }
            log_buf[n] = '\0';
            if (strstr(log_buf, "conftest[") == NULL
                || strstr(log_buf, "kept-err=42") == NULL
                || strstr(log_buf, "filtered-out-msg") != NULL) {
                return false;
            }
        }
    }

    /* 3. utmpx (<utmpx.h>): setutxent, pututxline, getutxid, getutxline, getutxent, endutxent */
    if (is_micros) {
        static char utx_path[128];
        struct utmpx rec;
        struct utmpx query;
        struct utmpx *got;
        int count = 0;

        if (snprintf(utx_path, sizeof(utx_path), "%s/conformance_utmpx.db", scratch_dir) <= 0) {
            return false;
        }
        (void)unlink(utx_path);
        (void)setenv("MICROS_UTMPX_PATH", utx_path, 1);
        setutxent();

        memset(&rec, 0, sizeof(rec));
        rec.ut_type = BOOT_TIME;
        memcpy(rec.ut_id, "boot", 4);
        rec.ut_tv.tv_sec = 1000;
        if (pututxline(&rec) == NULL) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }

        memset(&rec, 0, sizeof(rec));
        rec.ut_type = USER_PROCESS;
        memcpy(rec.ut_id, "p001", 4);
        memcpy(rec.ut_user, "alice", 5);
        memcpy(rec.ut_line, "pts/0", 5);
        rec.ut_pid = getpid();
        rec.ut_tv.tv_sec = 1005;
        if (pututxline(&rec) == NULL) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }

        setutxent();
        memset(&query, 0, sizeof(query));
        query.ut_type = USER_PROCESS;
        memcpy(query.ut_id, "p001", 4);
        got = getutxid(&query);
        if (got == NULL || strcmp(got->ut_user, "alice") != 0 || got->ut_pid != getpid()) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }

        /* Also exercise getutxline on pts/0 before transitioning to DEAD_PROCESS. */
        setutxent();
        memset(&query, 0, sizeof(query));
        memcpy(query.ut_line, "pts/0", 5);
        got = getutxline(&query);
        if (got == NULL || strcmp(got->ut_user, "alice") != 0) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }

        /* Update record in-place via pututxline -> DEAD_PROCESS, verify count stays 2! */
        rec.ut_type = DEAD_PROCESS;
        if (pututxline(&rec) == NULL) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }
        setutxent();
        while (getutxent() != NULL) {
            ++count;
        }
        /* Truncate DB while cursor is at EOF -> pututxline must append at real EOF (offset 0). */
        if (truncate(utx_path, 0) != 0 || pututxline(&rec) == NULL) {
            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            return false;
        }
        {
            struct stat ust;
            bool size_ok = (stat(utx_path, &ust) == 0 && (size_t)ust.st_size == sizeof(rec));

            endutxent();
            (void)unlink(utx_path);
            (void)unsetenv("MICROS_UTMPX_PATH");
            if (count != 2 || !size_ok) {
                return false;
            }
        }
    } else {
        setutxent();
        (void)getutxent();
        endutxent();
    }
    return true;

ftw_fail:
    (void)unlink(sym_good);
    (void)unlink(sym_dead);
    (void)unlink(leaf_file);
    (void)rmdir(sub_dir);
    (void)rmdir(root_dir);
    return false;
}

static __attribute__((noinline)) bool workload_xsi_full_sub(const char *scratch_dir)
{
    char b1[] = "/usr/local/bin/";
    char d1[] = "/usr/local/bin/";
    char sw_out[4];
    char lck_path[128];
    int fd;

    if (sysconf(_SC_XOPEN_UNIX) <= 0L || sysconf(_SC_XOPEN_VERSION) < 700L) {
        return false;
    }
    long hid = gethostid();
    if (strcmp(basename(b1), "bin") != 0 || strcmp(dirname(d1), "/usr/local") != 0
        || a64l(l64a(987654L)) != 987654L || ffs(0x10) != 5 || hid != gethostid()) {
        return false;
    }
    swab("ABCD", sw_out, 4);
    if (memcmp(sw_out, "BADC", 4U) != 0) {
        return false;
    }
    if (snprintf(lck_path, sizeof(lck_path), "%s/xsi_lockf.dat", scratch_dir) <= 0) {
        return false;
    }
    fd = open(lck_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write_full_fd(fd, "lockdata", 8U) != 0 || lseek(fd, 0, SEEK_SET) != 0) {
        if (fd >= 0) (void)close(fd);
        (void)unlink(lck_path);
        return false;
    }
    bool lck_ok = (lockf(fd, F_TLOCK, 8) == 0 && lockf(fd, F_TEST, 8) == 0 && lockf(fd, F_ULOCK, 8) == 0);
    (void)close(fd);
    (void)unlink(lck_path);
    return lck_ok;
}

int main(int argc, char **argv)
{
    const char *scratch_dir = getenv("TMPDIR");
    const char *self_path = (argc > 0 && argv != NULL) ? argv[0] : NULL;

    if (argc >= 3 && argv != NULL && strcmp(argv[1], "--spawn-child") == 0) {
        return run_spawn_child_helper(argc, argv);
    }
    if (scratch_dir == NULL || scratch_dir[0] == '\0' || access(scratch_dir, W_OK) != 0) {
        scratch_dir = (access("/tmp", W_OK) == 0) ? "/tmp" : "/etc";
    }
    if (!workload_mt_tcp_service()) {
        (void)fprintf(stderr, "workload_mt_tcp_service failed\n");
        return 1;
    }
    if (!workload_mp_shm_sem_flock(scratch_dir)) {
        (void)fprintf(stderr, "workload_mp_shm_sem_flock failed\n");
        return 1;
    }
    if (!workload_profile_mq_regex_clock()) {
        (void)fprintf(stderr, "workload_profile_mq_regex_clock failed\n");
        return 1;
    }
    if (!workload_minimum_ceilings()) {
        (void)fprintf(stderr, "workload_minimum_ceilings failed\n");
        return 1;
    }
    if (!workload_calendar_time_sub()) {
        (void)fprintf(stderr, "workload_calendar_time_sub failed\n");
        return 1;
    }
    if (!workload_stdio_lock_and_tsf_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_stdio_lock_and_tsf_sub failed\n");
        return 1;
    }
    if (!workload_stdio_cancel_unlock_sub()) {
        (void)fprintf(stderr, "workload_stdio_cancel_unlock_sub failed\n");
        return 1;
    }
    if (!workload_wchar_wctype_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_wchar_wctype_sub failed\n");
        return 1;
    }
    if (!workload_iconv_sub()) {
        (void)fprintf(stderr, "workload_iconv_sub failed\n");
        return 1;
    }
    if (!workload_statvfs_and_priority_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_statvfs_and_priority_sub failed\n");
        return 1;
    }
    /* Run mlock before workload_sio_sub starts the detached AIO worker thread so per-process ru_minflt is deterministic. */
    if (!workload_mlock_sub(self_path, scratch_dir)) {
        (void)fprintf(stderr, "workload_mlock_sub failed\n");
        return 1;
    }
    if (!workload_sio_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_sio_sub failed\n");
        return 1;
    }
    if (!workload_cpt_tct_sub()) {
        (void)fprintf(stderr, "workload_cpt_tct_sub failed\n");
        return 1;
    }
    if (!workload_spawn_sub(self_path, scratch_dir)) {
        (void)fprintf(stderr, "workload_spawn_sub failed\n");
        return 1;
    }
    /* Run ftw/syslog/utmpx before SysV IPC keeps the 2-block /.sysv_reg mapped until exit. */
    if (!workload_xsi_ftw_syslog_utmpx_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_xsi_ftw_syslog_utmpx_sub failed\n");
        return 1;
    }
    if (!workload_xsi_sysv_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_xsi_sysv_sub failed\n");
        return 1;
    }
    if (!workload_xsi_full_sub(scratch_dir)) {
        (void)fprintf(stderr, "workload_xsi_full_sub failed\n");
        return 1;
    }
    (void)printf("MICROS_POSIX_CONFORMANCE_WORKLOAD_PASS\n");
    (void)fflush(stdout);
    return 0;
}
