#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <semaphore.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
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

static void *tcp_server_thread(void *arg)
{
    struct tcp_srv_ctx *ctx = (struct tcp_srv_ctx *)arg;
    unsigned char payload[128];
    char go = 'R';

    if (write_full_fd(ctx->ready_pipe_w, &go, 1) != 0) {
        ctx->failed = 1;
        return NULL;
    }
    for (int round = 0; round < 2; ++round) {
        struct pollfd pfd = {.fd = ctx->listen_fd, .events = POLLIN, .revents = 0};
        int cfd;

        if (poll(&pfd, 1, 5000) != 1 || (pfd.revents & POLLIN) == 0) {
            ctx->failed = 1;
            break;
        }
        cfd = accept(ctx->listen_fd, NULL, NULL);
        if (cfd < 0) {
            ctx->failed = 1;
            break;
        }
        for (int msg = 0; msg < 3; ++msg) {
            struct tcp_frame_hdr hdr;
            uint32_t expect;

            if (read_full_fd(cfd, &hdr, sizeof(hdr)) != 0 || hdr.len > sizeof(payload)) {
                ctx->failed = 1;
                break;
            }
            if (read_full_fd(cfd, payload, hdr.len) != 0) {
                ctx->failed = 1;
                break;
            }
            expect = fnv1a_u32(payload, hdr.len);
            if (expect != hdr.csum) {
                ctx->failed = 1;
                break;
            }
            for (size_t i = 0; i < hdr.len; ++i) {
                payload[i] ^= 0x5AU;
            }
            hdr.csum = fnv1a_u32(payload, hdr.len);
            if (
                write_full_fd(cfd, &hdr, sizeof(hdr)) != 0
                || write_full_fd(cfd, payload, hdr.len) != 0
            ) {
                ctx->failed = 1;
                break;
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

static __attribute__((noinline)) bool workload_mt_tcp_service(void)
{
    struct sigaction sa;
    struct sockaddr_in addr;
    socklen_t alen = (socklen_t)sizeof(addr);
    int pfd[2] = {-1, -1};
    int lfd = -1;
    struct tcp_srv_ctx ctx;
    pthread_t th;
    bool joined = false;
    bool ok = false;
    char ready = 0;
    int opt = 1;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPIPE, &sa, NULL) != 0) return false;

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return false;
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
    if (pthread_mutex_init(&ctx.mu, NULL) != 0 || pthread_cond_init(&ctx.cv, NULL) != 0) {
        goto done;
    }
    if (pthread_create(&th, NULL, tcp_server_thread, &ctx) != 0) {
        (void)pthread_cond_destroy(&ctx.cv);
        (void)pthread_mutex_destroy(&ctx.mu);
        goto done;
    }
    if (read_full_fd(pfd[0], &ready, 1) != 0 || ready != 'R') {
        goto join_out;
    }

    ok = true;
    for (int round = 0; round < 2 && ok; ++round) {
        int cfd = socket(AF_INET, SOCK_STREAM, 0);

        if (cfd < 0 || connect(cfd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
            if (cfd >= 0) (void)close(cfd);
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
    if (ctx.failed || ctx.served != 2) {
        ok = false;
    }

join_out:
    (void)pthread_join(th, NULL);
    joined = true;
    (void)pthread_cond_destroy(&ctx.cv);
    (void)pthread_mutex_destroy(&ctx.mu);
done:
    if (!joined) {
        /* Already cleaned up */
    }
    if (pfd[0] >= 0) (void)close(pfd[0]);
    if (pfd[1] >= 0) (void)close(pfd[1]);
    if (lfd >= 0) (void)close(lfd);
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
            || getrusage(RUSAGE_CHILDREN, &ru) != 0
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

static __attribute__((noinline)) bool workload_profile_mq_regex_clock(void)
{
    regex_t re;
    regmatch_t pm[3];
    struct utsname uts;
    struct timespec t0;
    struct timespec t1;
    struct timespec req = {.tv_sec = 0, .tv_nsec = 10000000L};

    /* Verify core POSIX.1-2024 compile-time vs runtime sysconf consistency. */
    if (
        !check_posix_option(_SC_VERSION, _POSIX_VERSION)
        || !check_posix_option(_SC_2_VERSION, _POSIX2_VERSION)
        || sysconf(_SC_PAGESIZE) < 4096L
        || !check_posix_option(_SC_JOB_CONTROL, _POSIX_JOB_CONTROL)
        || !check_posix_option(_SC_SAVED_IDS, _POSIX_SAVED_IDS)
        || !check_posix_option(_SC_THREADS, _POSIX_THREADS)
        || !check_posix_option(_SC_THREAD_ATTR_STACKADDR, _POSIX_THREAD_ATTR_STACKADDR)
        || !check_posix_option(_SC_THREAD_ATTR_STACKSIZE, _POSIX_THREAD_ATTR_STACKSIZE)
        || !check_posix_option(_SC_THREAD_PROCESS_SHARED, _POSIX_THREAD_PROCESS_SHARED)
        || !check_posix_option(_SC_TIMERS, _POSIX_TIMERS)
        || !check_posix_option(_SC_MONOTONIC_CLOCK, _POSIX_MONOTONIC_CLOCK)
        || !check_posix_option(_SC_CLOCK_SELECTION, _POSIX_CLOCK_SELECTION)
        || !check_posix_option(_SC_TIMEOUTS, _POSIX_TIMEOUTS)
        || !check_posix_option(_SC_MAPPED_FILES, _POSIX_MAPPED_FILES)
        || !check_posix_option(_SC_MEMORY_PROTECTION, _POSIX_MEMORY_PROTECTION)
        || !check_posix_option(_SC_SHARED_MEMORY_OBJECTS, _POSIX_SHARED_MEMORY_OBJECTS)
        || !check_posix_option(_SC_SEMAPHORES, _POSIX_SEMAPHORES)
        || !check_posix_option(_SC_MESSAGE_PASSING, _POSIX_MESSAGE_PASSING)
        || !check_posix_option(_SC_FSYNC, _POSIX_FSYNC)
        || !check_posix_option(_SC_BARRIERS, _POSIX_BARRIERS)
        || !check_posix_option(_SC_SPIN_LOCKS, _POSIX_SPIN_LOCKS)
        || !check_posix_option(_SC_READER_WRITER_LOCKS, _POSIX_READER_WRITER_LOCKS)
        || !check_posix_option(_SC_REGEXP, _POSIX_REGEXP)
        || !check_posix_option(_SC_SHELL, _POSIX_SHELL)
        || !check_posix_option(_SC_THREAD_SAFE_FUNCTIONS, _POSIX_THREAD_SAFE_FUNCTIONS)
        || !check_posix_option(_SC_CPUTIME, _POSIX_CPUTIME)
        || !check_posix_option(_SC_THREAD_CPUTIME, _POSIX_THREAD_CPUTIME)
        || !check_posix_option(_SC_REALTIME_SIGNALS, _POSIX_REALTIME_SIGNALS)
        || !check_posix_option(_SC_ASYNCHRONOUS_IO, _POSIX_ASYNCHRONOUS_IO)
        || !check_posix_option(_SC_PRIORITIZED_IO, _POSIX_PRIORITIZED_IO)
        || !check_posix_option(_SC_SYNCHRONIZED_IO, _POSIX_SYNCHRONIZED_IO)
        || !check_posix_option(_SC_RAW_SOCKETS, _POSIX_RAW_SOCKETS)
        || !check_posix_option(_SC_IPV6, _POSIX_IPV6)
        || !check_posix_option(_SC_SPAWN, _POSIX_SPAWN)
        || !check_posix_option(_SC_MEMLOCK, _POSIX_MEMLOCK)
        || !check_posix_option(_SC_TYPED_MEMORY_OBJECTS, _POSIX_TYPED_MEMORY_OBJECTS)
        || uname(&uts) != 0
        || uts.sysname[0] == '\0'
    ) {
        return false;
    }
    errno = 0;
    if (sysconf(99999) != -1 || errno != EINVAL) {
        return false;
    }

#if defined(_POSIX_MESSAGE_PASSING) && _POSIX_MESSAGE_PASSING > 0
    if (sysconf(_SC_MESSAGE_PASSING) < 200809L) {
        return false;
    }
    {
        char mq_name[64];
        struct mq_attr attr;
        mqd_t mq;
        char msg_buf[64];
        unsigned int prio = 0;
        ssize_t rlen;
        bool mq_ok = false;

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
        if (!mq_ok) return false;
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

    /* Monotonic clock + nanosleep */
    if (
        clock_gettime(CLOCK_MONOTONIC, &t0) != 0
        || nanosleep(&req, NULL) != 0
        || clock_gettime(CLOCK_MONOTONIC, &t1) != 0
    ) {
        return false;
    }
    if ((t1.tv_sec - t0.tv_sec) * INT64_C(1000000000) + (t1.tv_nsec - t0.tv_nsec) < INT64_C(10000000)) {
        return false;
    }
    return true;
}

int main(void)
{
    const char *scratch_dir = getenv("TMPDIR");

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
    (void)printf("MICROS_POSIX_CONFORMANCE_WORKLOAD_PASS\n");
    (void)fflush(stdout);
    return 0;
}
