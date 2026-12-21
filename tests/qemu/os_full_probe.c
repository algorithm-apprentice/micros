#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fmtmsg.h>
#include <libgen.h>
#include <ndbm.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <search.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond, code) \
    do { \
        if (!(cond)) { \
            printf("OS_FULL_PROBE_FAIL code=%d errno=%d\n", (code), errno); \
            return (code); \
        } \
    } while (0)

enum {
    WITNESS_SIZE = 140U * 1024U,
    PERSIST_SIZE = 4096U,
    SPAWN_ARG_COUNT = 28U,
    SPAWN_ENV_COUNT = 24U,
    CHILD_EXIT_CODE = 42,
};

/*
 * File-backed 140 KiB .rodata witness ensures this ELF exceeds both the
 * legacy 31-page image limit and the legacy 128 KiB executable file-size
 * limit, proving ADR-0207 lifted ELF loading end-to-end on real hardware.
 */
static const uint8_t elf_large_witness[WITNESS_SIZE] = {
    [0] = 0x5aU,
    [4096] = 0x11U,
    [65536] = 0x33U,
    [131072] = 0x77U,
    [WITNESS_SIZE - 1U] = 0xa5U,
};

static uint8_t mfs_expect_buf[PERSIST_SIZE];
static uint8_t mfs_io_buf[PERSIST_SIZE];

static pthread_barrier_t smp_barrier;
static pthread_mutex_t smp_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t smp_accum = 0U;
static atomic_uint smp_ready_count = 0U;

static int verify_elf_witness(void)
{
    uint32_t sum = 0U;

    for (size_t i = 0U; i < WITNESS_SIZE; i += 64U) {
        sum += elf_large_witness[i];
    }
    sum += elf_large_witness[WITNESS_SIZE - 1U];
    CHECK(elf_large_witness[0] == 0x5aU, 10);
    CHECK(elf_large_witness[4096] == 0x11U, 11);
    CHECK(elf_large_witness[65536] == 0x33U, 12);
    CHECK(elf_large_witness[131072] == 0x77U, 13);
    CHECK(elf_large_witness[WITNESS_SIZE - 1U] == 0xa5U, 14);
    CHECK(sum == (0x5aU + 0x11U + 0x33U + 0x77U + 0xa5U), 15);
    return 0;
}

static void fill_persist_pattern(uint8_t *buf)
{
    for (size_t i = 0U; i < PERSIST_SIZE; ++i) {
        buf[i] = (uint8_t)((i * 37U + 0x2dU) & 0xffU);
    }
    memcpy(buf, "MICROS_FULL_OS_PERSIST_V1:", 26U);
}

static uint16_t icmp_checksum(const uint8_t *buf, size_t len)
{
    uint32_t sum = 0U;

    for (size_t i = 0U; i + 1U < len; i += 2U) {
        sum += ((uint32_t)buf[i] << 8) | buf[i + 1U];
    }
    if ((len & 1U) != 0U) {
        sum += (uint32_t)buf[len - 1U] << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return (uint16_t)(~sum);
}

static int wait_readable(int fd, int timeout_ms)
{
    struct pollfd pfd;

    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms);
}

static int recv_all_exact(int fd, char *buf, size_t want)
{
    size_t got = 0U;

    while (got < want) {
        if (wait_readable(fd, 4000) <= 0) {
            return -1;
        }
        ssize_t n = read(fd, buf + got, want - got);

        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int verify_child_mode(int argc, char **argv)
{
    char expected_arg[16];
    char env_key[16];
    char expected_val[16];
    bool check_persist;

    CHECK(verify_elf_witness() == 0, 20);
    CHECK(argc == (int)SPAWN_ARG_COUNT, 21);
    CHECK(strcmp(argv[0], "osfulltest") == 0, 22);
    CHECK(strcmp(argv[1], "child") == 0, 23);
    check_persist = (strcmp(argv[2], "boot2") == 0);
    CHECK(check_persist || strcmp(argv[2], "boot1") == 0, 24);
    for (unsigned i = 3U; i < SPAWN_ARG_COUNT; ++i) {
        snprintf(expected_arg, sizeof(expected_arg), "a%02u", i);
        CHECK(strcmp(argv[i], expected_arg) == 0, 25);
    }
    for (unsigned i = 0U; i < SPAWN_ENV_COUNT; ++i) {
        const char *val;

        snprintf(env_key, sizeof(env_key), "OSFULL_E%02u", i);
        snprintf(expected_val, sizeof(expected_val), "v%02u", i);
        val = getenv(env_key);
        CHECK(val != NULL && strcmp(val, expected_val) == 0, 26);
    }
    if (check_persist) {
        int fd = open("/persist/osfull.dat", O_RDONLY);
        char hdr[26];

        CHECK(fd >= 0, 27);
        CHECK(read(fd, hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr), 28);
        CHECK(memcmp(hdr, "MICROS_FULL_OS_PERSIST_V1:", sizeof(hdr)) == 0, 29);
        CHECK(close(fd) == 0, 30);
    }
    return CHILD_EXIT_CODE;
}

static int run_wide_spawn_exec(const char *mode_tag)
{
    static char arg_storage[SPAWN_ARG_COUNT][16];
    static char env_storage[SPAWN_ENV_COUNT][20];
    static char *argv_vec[SPAWN_ARG_COUNT + 1U];
    static char *envp_vec[SPAWN_ENV_COUNT + 1U];
    pid_t pid;
    int status = 0;

    snprintf(arg_storage[0], sizeof(arg_storage[0]), "%s", "osfulltest");
    snprintf(arg_storage[1], sizeof(arg_storage[1]), "%s", "child");
    snprintf(arg_storage[2], sizeof(arg_storage[2]), "%s", mode_tag);
    for (unsigned i = 3U; i < SPAWN_ARG_COUNT; ++i) {
        snprintf(arg_storage[i], sizeof(arg_storage[i]), "a%02u", i);
    }
    for (unsigned i = 0U; i < SPAWN_ARG_COUNT; ++i) {
        argv_vec[i] = arg_storage[i];
    }
    argv_vec[SPAWN_ARG_COUNT] = NULL;

    for (unsigned i = 0U; i < SPAWN_ENV_COUNT; ++i) {
        snprintf(env_storage[i], sizeof(env_storage[i]), "OSFULL_E%02u=v%02u", i, i);
        envp_vec[i] = env_storage[i];
    }
    envp_vec[SPAWN_ENV_COUNT] = NULL;

    pid = fork();
    CHECK(pid >= 0, 35);
    if (pid == 0) {
        execve("/sbin/osfulltest", argv_vec, envp_vec);
        _exit(127);
    }
    CHECK(waitpid(pid, &status, 0) == pid, 36);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == CHILD_EXIT_CODE, 37);
    return 0;
}

static int run_tcp4_echo(const char *send_msg, const char *expect_msg)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in dst;
    struct sockaddr_in local;
    socklen_t len = (socklen_t)sizeof(local);
    char ipbuf[INET_ADDRSTRLEN];
    char rbuf[48];
    size_t msg_len = strlen(send_msg);

    CHECK(fd >= 0, 40);
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(8080U);
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst.sin_addr) == 1, 41);
    CHECK(connect(fd, (const struct sockaddr *)&dst, sizeof(dst)) == 0, 42);
    CHECK(getsockname(fd, (struct sockaddr *)&local, &len) == 0, 43);
    CHECK(inet_ntop(AF_INET, &local.sin_addr, ipbuf, sizeof(ipbuf)) != NULL, 44);
    CHECK(strcmp(ipbuf, "10.0.2.16") == 0, 45);
    CHECK(write(fd, send_msg, msg_len) == (ssize_t)msg_len, 46);
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(recv_all_exact(fd, rbuf, msg_len) == 0, 47);
    CHECK(memcmp(rbuf, expect_msg, msg_len) == 0, 48);
    CHECK(shutdown(fd, SHUT_WR) == 0, 49);
    CHECK(wait_readable(fd, 4000) > 0, 50);
    CHECK(read(fd, rbuf, sizeof(rbuf)) == 0, 51);
    CHECK(close(fd) == 0, 52);
    return 0;
}

static int run_dns_v4_v6(void)
{
    struct addrinfo hints;
    struct addrinfo *ai = NULL;
    bool got_v4 = false;
    bool got_v6 = false;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    CHECK(getaddrinfo("peer.micros.test", "8080", &hints, &ai) == 0 && ai != NULL, 60);
    for (struct addrinfo *p = ai; p != NULL; p = p->ai_next) {
        char host[64];

        if (p->ai_family == AF_INET) {
            const struct sockaddr_in *s4 = (const struct sockaddr_in *)p->ai_addr;

            CHECK(inet_ntop(AF_INET, &s4->sin_addr, host, sizeof(host)) != NULL, 61);
            if (strcmp(host, "10.0.2.2") == 0) {
                got_v4 = true;
            }
        } else if (p->ai_family == AF_INET6) {
            CHECK(getnameinfo(p->ai_addr, p->ai_addrlen, host, sizeof(host), NULL, 0,
                              NI_NUMERICHOST) == 0, 62);
            if (strcmp(host, "fd00::2") == 0) {
                got_v6 = true;
            }
        }
    }
    freeaddrinfo(ai);
    CHECK(got_v4 && got_v6, 63);
    return 0;
}

static int run_udp6_and_icmp4(void)
{
    int ufd = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_in6 dst6;
    char rbuf[48];
    ssize_t n = -1;

    CHECK(ufd >= 0, 70);
    memset(&dst6, 0, sizeof(dst6));
    dst6.sin6_family = AF_INET6;
    dst6.sin6_port = htons(7778U);
    CHECK(inet_pton(AF_INET6, "fd00::2", &dst6.sin6_addr) == 1, 71);
    for (int attempt = 0; attempt < 4; ++attempt) {
        CHECK(sendto(ufd, "full-v6", 7U, 0, (const struct sockaddr *)&dst6, sizeof(dst6)) == 7, 72);
        if (wait_readable(ufd, 1000) > 0) {
            memset(rbuf, 0, sizeof(rbuf));
            n = recvfrom(ufd, rbuf, sizeof(rbuf), MSG_DONTWAIT, NULL, NULL);
            if (n > 0) {
                break;
            }
        }
    }
    CHECK(n == 12 && memcmp(rbuf, "udp6:full-v6", 12U) == 0, 73);
    CHECK(close(ufd) == 0, 74);

    int r4 = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    struct sockaddr_in dst4;
    uint8_t pkt[24];
    uint8_t rx[96];

    CHECK(r4 >= 0, 75);
    memset(&dst4, 0, sizeof(dst4));
    dst4.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst4.sin_addr) == 1, 76);
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 8U;
    pkt[4] = 0x4fU;
    pkt[5] = 0x53U;
    pkt[7] = 0x01U;
    memcpy(pkt + 8, "osfull", 6U);
    uint16_t ck = icmp_checksum(pkt, 14U);

    pkt[2] = (uint8_t)(ck >> 8);
    pkt[3] = (uint8_t)ck;
    CHECK(sendto(r4, pkt, 14U, 0, (const struct sockaddr *)&dst4, sizeof(dst4)) == 14, 77);
    CHECK(wait_readable(r4, 4000) > 0, 78);
    n = recvfrom(r4, rx, sizeof(rx), MSG_DONTWAIT, NULL, NULL);
    CHECK(n >= 34, 79);
    size_t ihl = (size_t)(rx[0] & 0x0fU) * 4U;

    CHECK(ihl >= 20U && (size_t)n >= ihl + 14U, 80);
    CHECK(rx[ihl] == 0U && rx[ihl + 1U] == 0U, 81);
    CHECK(memcmp(rx + ihl + 8U, "osfull", 6U) == 0, 82);
    CHECK(close(r4) == 0, 83);
    return 0;
}

static void *worker_smp_compute(void *arg)
{
    uint64_t local = 0U;

    (void)arg;
    atomic_fetch_add_explicit(&smp_ready_count, 1U, memory_order_acq_rel);
    (void)pthread_barrier_wait(&smp_barrier);
    for (uint64_t i = 1U; i <= 20000U; ++i) {
        local += i;
    }
    if (pthread_mutex_lock(&smp_mutex) != 0) {
        return (void *)(intptr_t)90;
    }
    smp_accum += local;
    (void)pthread_mutex_unlock(&smp_mutex);
    return (void *)(intptr_t)0;
}

static void *worker_mfs_persist_write(void *arg)
{
    int fd;
    void *mapped;

    (void)arg;
    atomic_fetch_add_explicit(&smp_ready_count, 1U, memory_order_acq_rel);
    (void)pthread_barrier_wait(&smp_barrier);

    fd = open("/persist/osfull.dat", O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        return (void *)(intptr_t)91;
    }
    if (write(fd, mfs_expect_buf, PERSIST_SIZE) != (ssize_t)PERSIST_SIZE) {
        (void)close(fd);
        return (void *)(intptr_t)92;
    }
    if (fsync(fd) != 0) {
        (void)close(fd);
        return (void *)(intptr_t)93;
    }
    mapped = mmap(NULL, PERSIST_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        (void)close(fd);
        return (void *)(intptr_t)94;
    }
    if (memcmp(mapped, mfs_expect_buf, PERSIST_SIZE) != 0) {
        (void)munmap(mapped, PERSIST_SIZE);
        (void)close(fd);
        return (void *)(intptr_t)95;
    }
    /* Flip one byte through MAP_SHARED + msync and mirror in expected buffer. */
    ((uint8_t *)mapped)[4000] = 0xeeU;
    mfs_expect_buf[4000] = 0xeeU;
    if (msync(mapped, PERSIST_SIZE, MS_SYNC) != 0) {
        (void)munmap(mapped, PERSIST_SIZE);
        (void)close(fd);
        return (void *)(intptr_t)96;
    }
    if (munmap(mapped, PERSIST_SIZE) != 0 || close(fd) != 0) {
        return (void *)(intptr_t)97;
    }
    return (void *)(intptr_t)0;
}

static void *worker_net_dual_stack(void *arg)
{
    int rc;

    (void)arg;
    atomic_fetch_add_explicit(&smp_ready_count, 1U, memory_order_acq_rel);
    (void)pthread_barrier_wait(&smp_barrier);

    rc = run_dns_v4_v6();
    if (rc != 0) {
        return (void *)(intptr_t)rc;
    }
    rc = run_tcp4_echo("micros-full-os-boot1", "MICROS-FULL-OS-BOOT1");
    if (rc != 0) {
        return (void *)(intptr_t)rc;
    }
    rc = run_udp6_and_icmp4();
    if (rc != 0) {
        return (void *)(intptr_t)rc;
    }
    return (void *)(intptr_t)0;
}

static int osfull_int_cmp(const void *a, const void *b)
{
    int x = *(const int *)a;
    int y = *(const int *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static int g_osfull_twalk;

static void osfull_twalk_cb(const void *node, VISIT v, int depth)
{
    (void)node;
    (void)depth;
    if (v == leaf || v == postorder) ++g_osfull_twalk;
}

static int run_xsi_full_checks(void)
{
    /* *rand48, random/initstate/setstate, a64l/l64a */
    unsigned short xs[3] = {0x330eU, 7U, 0U};
    double dv = erand48(xs);
    long nv = nrand48(xs);
    long jv = jrand48(xs);
    char st1[64], st2[64];
    char *prev;

    srand48(42L);
    CHECK(dv >= 0.0 && dv < 1.0 && nv >= 0L && drand48() >= 0.0 && lrand48() >= 0L, 140);
    (void)jv;
    (void)mrand48();
    prev = initstate(77U, st1, sizeof(st1));
    CHECK(prev != NULL, 141);
    long r1 = random();
    CHECK(initstate(88U, st2, sizeof(st2)) == st1, 142);
    (void)random();
    CHECK(setstate(st1) == st2, 143);
    srandom(77U);
    CHECK(random() == r1, 144);
    (void)setstate(prev);
    CHECK(a64l(l64a(987654L)) == 987654L, 145);

    /* <search.h>: hsearch, tsearch/twalk/tdelete, lsearch/lfind, insque/remque */
    int d_val = 42;
    ENTRY e = {.key = (char *)"xsi_key", .data = &d_val};
    CHECK(hcreate(16U) != 0, 146);
    CHECK(hsearch(e, ENTER) != NULL, 147);
    ENTRY *found = hsearch(e, FIND);
    CHECK(found != NULL && *(int *)found->data == 42, 148);
    hdestroy();

    void *root = NULL;
    int keys[3] = {20, 10, 30};
    for (int i = 0; i < 3; ++i) {
        CHECK(tsearch(&keys[i], &root, osfull_int_cmp) != NULL, 149);
    }
    g_osfull_twalk = 0;
    twalk(root, osfull_twalk_cb);
    CHECK(g_osfull_twalk == 3 && tfind(&keys[1], &root, osfull_int_cmp) != NULL, 150);
    for (int i = 0; i < 3; ++i) {
        CHECK(tdelete(&keys[i], &root, osfull_int_cmp) != NULL, 151);
    }
    int larr[4] = {1, 2};
    size_t lnel = 2U;
    int lnew = 3;
    CHECK(lsearch(&lnew, larr, &lnel, sizeof(int), osfull_int_cmp) != NULL && lnel == 3U, 152);
    CHECK(lfind(&lnew, larr, &lnel, sizeof(int), osfull_int_cmp) == &larr[2], 153);
    struct { void *f; void *b; } q1 = {0, 0}, q2 = {0, 0};
    insque(&q1, NULL);
    insque(&q2, &q1);
    CHECK(q1.f == &q2 && q2.b == &q1, 154);
    remque(&q2);
    CHECK(q1.f == NULL, 155);

    /* <fmtmsg.h>, <libgen.h>, strptime/getdate (including validation & wday/yday), swab */
    CHECK(fmtmsg(MM_SOFT, "UX:osfull", MM_INFO, "quiet", MM_NULLACT, MM_NULLTAG) == MM_OK, 156);
    CHECK(fmtmsg(MM_PRINT, "UX:osfull", -1, "badsev", MM_NULLACT, MM_NULLTAG) == MM_NOTOK, 156);
    char b1[] = "/usr/bin/";
    char d1[] = "/usr/bin/";
    CHECK(strcmp(basename(b1), "bin") == 0 && strcmp(dirname(d1), "/usr") == 0, 157);
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    CHECK(strptime("2026-12-11 10:20:30", "%F %T", &tm) != NULL
        && tm.tm_year == 126 && tm.tm_mon == 11 && tm.tm_mday == 11 && tm.tm_sec == 30, 158);

    int mfd = open("/tmp/xsi_datemsk", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(mfd >= 0 && write(mfd, "%Y-%m-%d\n", 9U) == 9, 159);
    CHECK(close(mfd) == 0, 160);
    (void)setenv("DATEMSK", "/tmp/xsi_datemsk", 1);
    struct tm *gd = getdate("  2026-12-12");
    CHECK(gd != NULL && gd->tm_year == 126 && gd->tm_mon == 11 && gd->tm_mday == 12
        && gd->tm_wday == 6 && gd->tm_yday == 345, 161);
    CHECK(getdate("2026-02-31") == NULL && getdate_err == 8, 161);
    (void)unsetenv("DATEMSK");
    (void)unlink("/tmp/xsi_datemsk");

    char sw_out[4];
    swab("ABCD", sw_out, 4);
    CHECK(memcmp(sw_out, "BADC", 4U) == 0 && gethostid() == gethostid(), 162);
    CHECK(sysconf(_SC_XOPEN_SHM) == 1L, 163);
    posix_tnode *tn_chk = NULL;
    (void)tn_chk;
    return 0;
}

static volatile sig_atomic_t rlim_got_xfsz = 0;
static volatile sig_atomic_t rlim_got_xcpu = 0;
static char rlim_proc_buf[1024];

static void rlim_xfsz_handler(int signo)
{
    if (signo == SIGXFSZ) {
        ++rlim_got_xfsz;
    }
}

static void rlim_xcpu_handler(int signo)
{
    if (signo == SIGXCPU) {
        ++rlim_got_xcpu;
    }
}

static int run_rlimit_enforcement_checks(void)
{
    pid_t pid = fork();
    int st = 0;

    CHECK(pid >= 0, 170);
    if (pid == 0) {
        struct rlimit rl;
        struct sigaction sa;
        int fd3, fd4, lfd;
        int pfd[2];
        void *m1;
        void *m2;
        ssize_t n;

        /* 1. RLIMIT_NOFILE enforced across open, pipe, dup, dup2, F_DUPFD, socket. */
        rl.rlim_cur = 5;
        rl.rlim_max = 16;
        if (setrlimit(RLIMIT_NOFILE, &rl) != 0) _exit(1);
        if (sysconf(_SC_OPEN_MAX) != 5L) _exit(2);
        fd3 = open("/tmp/rlim_n2.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd3 != 3) _exit(3);
        fd4 = open("/tmp/rlim_n2.dat", O_RDONLY);
        if (fd4 != 4) _exit(4);
        if (open("/tmp/rlim_n2.dat", O_RDONLY) != -1 || errno != EMFILE) _exit(5);
        if (pipe(pfd) != -1 || errno != EMFILE) _exit(6);
        if (dup(1) != -1 || errno != EMFILE) _exit(7);
        if (dup2(1, 5) != -1 || errno != EBADF) _exit(8);
        if (fcntl(1, F_DUPFD, 5) != -1 || errno != EINVAL) _exit(9);
        if (socket(AF_UNIX, SOCK_STREAM, 0) != -1 || errno != EMFILE) _exit(10);
        if (close(fd4) != 0) _exit(11);

        /* 2. RLIMIT_FSIZE clamped partial write + SIGXFSZ/EFBIG on write/ftruncate/truncate. */
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = rlim_xfsz_handler;
        if (sigaction(SIGXFSZ, &sa, NULL) != 0) _exit(12);
        rl.rlim_cur = 10;
        rl.rlim_max = 20;
        if (setrlimit(RLIMIT_FSIZE, &rl) != 0) _exit(13);
        if (write(fd3, "012345", 6U) != 6) _exit(14);
        if (write(fd3, "abcdefgh", 8U) != 4 || rlim_got_xfsz != 0) _exit(15);
        if (write(fd3, "X", 1U) != -1 || errno != EFBIG || rlim_got_xfsz != 1) _exit(16);
        if (ftruncate(fd3, 11) != -1 || errno != EFBIG || rlim_got_xfsz != 2) _exit(17);
        if (truncate("/tmp/rlim_n2.dat", 11) != -1 || errno != EFBIG || rlim_got_xfsz != 3) _exit(18);
        if (ftruncate(fd3, 5) != 0) _exit(19);
        /* Multi-chunk writev straddling 4 KiB-aligned RLIMIT_FSIZE must return 4096 WITHOUT raising SIGXFSZ! */
        {
            struct iovec iov[2];
            int before = rlim_got_xfsz;

            rl.rlim_cur = 4096;
            rl.rlim_max = 8192;
            if (setrlimit(RLIMIT_FSIZE, &rl) != 0) _exit(34);
            if (lseek(fd3, 0, SEEK_SET) != 0) _exit(35);
            iov[0].iov_base = mfs_io_buf;
            iov[0].iov_len = 4096U;
            iov[1].iov_base = mfs_io_buf;
            iov[1].iov_len = 100U;
            if (writev(fd3, iov, 2) != 4096 || rlim_got_xfsz != before) _exit(36);
            rl.rlim_cur = 10;
            rl.rlim_max = 20;
            if (setrlimit(RLIMIT_FSIZE, &rl) != 0) _exit(37);
        }
        if (close(fd3) != 0 || unlink("/tmp/rlim_n2.dat") != 0) _exit(20);

        /* 3. RLIMIT_DATA and RLIMIT_AS enforced in VM (ENOMEM).
         * With the 256 KiB guarded demand-paged main stack (ADR-0258), baseline private anon
         * mappings are ~320 KiB, so 512 KiB allows +128 KiB while rejecting +256 KiB. */
        rl.rlim_cur = 512U * 1024U;
        rl.rlim_max = 1024U * 1024U;
        if (setrlimit(RLIMIT_DATA, &rl) != 0) _exit(21);
        m1 = mmap(NULL, 128U * 1024U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m1 == MAP_FAILED) _exit(22);
        if (mmap(NULL, 256U * 1024U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
            != MAP_FAILED || errno != ENOMEM) _exit(23);
        m2 = mmap(NULL, 256U * 1024U, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (m2 == MAP_FAILED) _exit(24);
        if (munmap(m2, 256U * 1024U) != 0 || munmap(m1, 128U * 1024U) != 0) _exit(25);

        rl.rlim_cur = 4096;
        rl.rlim_max = 4096;
        if (setrlimit(RLIMIT_AS, &rl) != 0) _exit(26);
        if (mmap(NULL, 4096U, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0)
            != MAP_FAILED || errno != ENOMEM) _exit(27);

        /* 4. Live /proc/self/limits reflects synced limits and stat().st_size matches read size! */
        {
            struct stat lst;

            if (stat("/proc/self/limits", &lst) != 0 || lst.st_size <= 0) _exit(38);
            lfd = open("/proc/self/limits", O_RDONLY);
            if (lfd < 0) _exit(28);
            n = read(lfd, rlim_proc_buf, sizeof(rlim_proc_buf) - 1U);
            if (close(lfd) != 0 || n <= 0 || lst.st_size != n) _exit(29);
        }
        rlim_proc_buf[n] = '\0';
        if (strstr(rlim_proc_buf, "Max file size") == NULL
            || strstr(rlim_proc_buf, "Max address space") == NULL
            || strstr(rlim_proc_buf, "4096") == NULL
            || strstr(rlim_proc_buf, "Max open files") == NULL) _exit(30);

        /* 4b. RLIMIT_NOFILE == 0 -> fcntl(F_DUPFD, 0) yields EINVAL while dup() yields EMFILE. */
        rl.rlim_cur = 0;
        rl.rlim_max = 16;
        if (setrlimit(RLIMIT_NOFILE, &rl) != 0) _exit(39);
        if (fcntl(1, F_DUPFD, 0) != -1 || errno != EINVAL) _exit(40);
        if (dup(1) != -1 || errno != EMFILE) _exit(41);

        /* 5. RLIMIT_CPU soft=0 delivers SIGXCPU cleanly. */
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = rlim_xcpu_handler;
        if (sigaction(SIGXCPU, &sa, NULL) != 0) _exit(31);
        rl.rlim_cur = 0;
        rl.rlim_max = 5;
        if (setrlimit(RLIMIT_CPU, &rl) != 0) _exit(32);
        {
            struct timespec t0 = {0, 0};
            struct timespec tn = {0, 0};
            volatile uint64_t spin = 0;

            (void)clock_gettime(CLOCK_MONOTONIC, &t0);
            for (uint64_t iter = 0; rlim_got_xcpu == 0; ++iter) {
                spin += iter;
                if ((iter & UINT64_C(0xffff)) == UINT64_C(0xffff)) {
                    int64_t dsec;
                    int64_t dnsec;

                    (void)clock_gettime(CLOCK_MONOTONIC, &tn);
                    dsec = (int64_t)tn.tv_sec - (int64_t)t0.tv_sec;
                    dnsec = (int64_t)tn.tv_nsec - (int64_t)t0.tv_nsec;
                    if (dsec > 2 || (dsec == 2 && dnsec >= 0)) {
                        break;
                    }
                }
            }
            (void)spin;
        }
        if (rlim_got_xcpu == 0) _exit(33);
        _exit(0);
    }
    CHECK(waitpid(pid, &st, 0) == pid, 171);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, 172 + (WIFEXITED(st) ? WEXITSTATUS(st) : 90));
    return 0;
}

static int copy_and_patch_eflags(
    const char *src_path,
    const char *dst_path,
    mode_t mode,
    uint8_t flag_or
)
{
    int sfd = open(src_path, O_RDONLY);
    int dfd = -1;
    size_t offset = 0U;

    if (sfd < 0) {
        return -1;
    }
    dfd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (dfd < 0) {
        (void)close(sfd);
        return -1;
    }
    for (;;) {
        ssize_t n = read(sfd, mfs_io_buf, sizeof(mfs_io_buf));

        if (n < 0) {
            (void)close(dfd);
            (void)close(sfd);
            (void)unlink(dst_path);
            return -1;
        }
        if (n == 0) {
            break;
        }
        if (offset == 0U && n > 48) {
            mfs_io_buf[48] |= flag_or;
        }
        if (write(dfd, mfs_io_buf, (size_t)n) != n) {
            (void)close(dfd);
            (void)close(sfd);
            (void)unlink(dst_path);
            return -1;
        }
        offset += (size_t)n;
    }
    if (close(dfd) != 0 || close(sfd) != 0 || offset < 64U) {
        (void)unlink(dst_path);
        return -1;
    }
    return 0;
}

static int run_rv64imac_abi_checks(int check_persisted_elfs)
{
    /* ADR-0259: Verify kernel keeps sstatus.FS=Off so hardware FP instruction traps with SIGILL. */
    pid_t pid = fork();
    int st = 0;

    CHECK(pid >= 0, 180);
    if (pid == 0) {
        uint32_t *code = (uint32_t *)mmap(
            NULL, 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
        );
        void (*fn)(void) = NULL;

        if (code == MAP_FAILED) {
            _exit(40);
        }
        code[0] = UINT32_C(0x02000053); /* RV64D fadd.d f0, f0, f0 */
        code[1] = UINT32_C(0x00008067); /* ret */
        if (mprotect(code, 4096U, PROT_READ | PROT_EXEC) != 0) {
            _exit(41);
        }
        memcpy(&fn, &code, sizeof(fn));
        fn();
        _exit(42);
    }
    CHECK(waitpid(pid, &st, 0) == pid, 181);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGILL, 182);

    if (check_persisted_elfs != 0) {
        /* Verify dlopen() rejects EF_RISCV_FLOAT_ABI_DOUBLE (0x4) shared objects. */
        void *h;
        const char *de;
        char *const av[] = {"bad_fpabi_pie", NULL};
        char *const ev[] = {NULL};

        CHECK(copy_and_patch_eflags("/usr/libexec/osfull/libfplug.so", "/tmp/bad_fpabi.so", 0644, 0x4U) == 0, 183);
        h = dlopen("/tmp/bad_fpabi.so", RTLD_NOW);
        de = dlerror();
        (void)unlink("/tmp/bad_fpabi.so");
        CHECK(h == NULL, 184);
        CHECK(de != NULL && strstr(de, "incompatible RISC-V ABI") != NULL, 185);

        /* Verify VFS execve() rejects EF_RISCV_FLOAT_ABI_DOUBLE (0x4) PT_INTERP PIE with ENOEXEC. */
        CHECK(copy_and_patch_eflags("/usr/libexec/osfull/hello", "/tmp/bad_fpabi_pie", 0755, 0x4U) == 0, 186);
        errno = 0;
        {
            int rc = execve("/tmp/bad_fpabi_pie", av, ev);
            int saved = errno;

            (void)unlink("/tmp/bad_fpabi_pie");
            CHECK(rc == -1 && saved == ENOEXEC, 187);
        }
    }
    return 0;
}

static uint64_t osfull_monotonic_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static uint64_t osfull_bench_unit(uint32_t id)
{
    uint64_t x = UINT64_C(0x517cc1b727220a95) ^ ((uint64_t)id + 1U);

    for (uint32_t k = 0U; k < 20000000U; ++k) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x += k + 1U;
    }
    return x | 1U;
}

struct m20_io_arg {
    pthread_barrier_t *barrier;
    uint32_t id;
    uint64_t bench_out;
};

static uint8_t m20_wbuf[2][4096];
static uint8_t m20_rbuf[2][4096];
static uint8_t m20_pipe_tx[512];
static uint8_t m20_pipe_rx[512];
static char m20_lsbuf[2048];

static void *worker_m20_async_mfs(void *raw)
{
    struct m20_io_arg *arg = (struct m20_io_arg *)raw;
    char path[32];
    uint8_t *wbuf = m20_wbuf[arg->id & 1U];
    uint8_t *rbuf = m20_rbuf[arg->id & 1U];
    int fd;

    snprintf(path, sizeof(path), "/persist/m20_w%u.dat", arg->id);
    (void)pthread_barrier_wait(arg->barrier);
    fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        return (void *)(intptr_t)210;
    }
    for (uint32_t blk = 0U; blk < 4U; ++blk) {
        uint8_t fill = (uint8_t)(0x20U + arg->id * 16U + blk);

        memset(wbuf, fill, 4096U);
        if (write(fd, wbuf, 4096U) != 4096) {
            (void)close(fd);
            return (void *)(intptr_t)211;
        }
    }
    if (lseek(fd, 0, SEEK_SET) != 0) {
        (void)close(fd);
        return (void *)(intptr_t)212;
    }
    for (uint32_t blk = 0U; blk < 4U; ++blk) {
        uint8_t fill = (uint8_t)(0x20U + arg->id * 16U + blk);

        memset(rbuf, 0, 4096U);
        if (read(fd, rbuf, 4096U) != 4096) {
            (void)close(fd);
            return (void *)(intptr_t)213;
        }
        for (size_t i = 0U; i < 4096U; i += 64U) {
            if (rbuf[i] != fill) {
                (void)close(fd);
                return (void *)(intptr_t)214;
            }
        }
    }
    if (close(fd) != 0 || unlink(path) != 0) {
        return (void *)(intptr_t)215;
    }
    return (void *)(intptr_t)0;
}

static void *worker_m20_pipe_stream(void *raw)
{
    struct m20_io_arg *arg = (struct m20_io_arg *)raw;
    int pfd[2];

    (void)pthread_barrier_wait(arg->barrier);
    if (pipe(pfd) != 0) {
        return (void *)(intptr_t)216;
    }
    for (uint32_t i = 0U; i < 64U; ++i) {
        uint8_t tag = (uint8_t)(0x80U + (i & 0x3fU));

        memset(m20_pipe_tx, tag, sizeof(m20_pipe_tx));
        memset(m20_pipe_rx, 0, sizeof(m20_pipe_rx));
        if (write(pfd[1], m20_pipe_tx, sizeof(m20_pipe_tx)) != (ssize_t)sizeof(m20_pipe_tx)
            || read(pfd[0], m20_pipe_rx, sizeof(m20_pipe_rx)) != (ssize_t)sizeof(m20_pipe_rx)
            || m20_pipe_rx[0] != tag || m20_pipe_rx[sizeof(m20_pipe_rx) - 1U] != tag) {
            (void)close(pfd[0]);
            (void)close(pfd[1]);
            return (void *)(intptr_t)217;
        }
    }
    (void)close(pfd[0]);
    (void)close(pfd[1]);
    return (void *)(intptr_t)0;
}

static void *worker_m20_bench(void *raw)
{
    struct m20_io_arg *arg = (struct m20_io_arg *)raw;

    (void)pthread_barrier_wait(arg->barrier);
    arg->bench_out = osfull_bench_unit(arg->id);
    (void)pthread_barrier_wait(arg->barrier);
    return (void *)(intptr_t)(arg->bench_out == 0U ? 218 : 0);
}

static int run_m20_async_vfs_and_lockstat_bench(bool print_metrics)
{
    pthread_barrier_t bar;
    pthread_t tids[3];
    struct m20_io_arg args[4];
    void *ret = NULL;
    uint64_t t0;
    uint64_t t1_ns;
    uint64_t t4_ns;
    uint64_t seq_sum = 0U;
    uint64_t par_sum = 0U;

    /* 1. 4-hart concurrent async SENDA MFS disk I/O (2 files) + pipe stream + /proc/lockstat reads. */
    CHECK(pthread_barrier_init(&bar, NULL, 4U) == 0, 220);
    for (uint32_t i = 0U; i < 4U; ++i) {
        args[i].barrier = &bar;
        args[i].id = i;
        args[i].bench_out = 0U;
    }
    CHECK(pthread_create(&tids[0], NULL, worker_m20_async_mfs, &args[0]) == 0, 221);
    CHECK(pthread_create(&tids[1], NULL, worker_m20_async_mfs, &args[1]) == 0, 222);
    CHECK(pthread_create(&tids[2], NULL, worker_m20_pipe_stream, &args[2]) == 0, 223);
    (void)pthread_barrier_wait(&bar);
    for (int sample = 0; sample < 4; ++sample) {
        int fd = open("/proc/lockstat", O_RDONLY);
        ssize_t n;

        CHECK(fd >= 0, 224);
        n = read(fd, m20_lsbuf, sizeof(m20_lsbuf) - 1U);
        CHECK(n > 0, 225);
        CHECK(close(fd) == 0, 226);
    }
    for (size_t i = 0U; i < 3U; ++i) {
        CHECK(pthread_join(tids[i], &ret) == 0 && (intptr_t)ret == 0, 227 + (int)i);
    }
    CHECK(pthread_barrier_destroy(&bar) == 0, 230);

    /* 2. Deterministic 1-hart vs 4-hart speedup benchmark. */
    t0 = osfull_monotonic_ns();
    for (uint32_t i = 0U; i < 4U; ++i) {
        uint64_t r = osfull_bench_unit(i);

        CHECK(r != 0U, 231);
        seq_sum ^= r;
    }
    t1_ns = osfull_monotonic_ns() - t0;

    CHECK(pthread_barrier_init(&bar, NULL, 4U) == 0, 232);
    for (uint32_t i = 0U; i < 4U; ++i) {
        args[i].barrier = &bar;
        args[i].id = i;
        args[i].bench_out = 0U;
    }
    for (uint32_t i = 1U; i < 4U; ++i) {
        CHECK(pthread_create(&tids[i - 1U], NULL, worker_m20_bench, &args[i]) == 0, 233);
    }
    (void)pthread_barrier_wait(&bar);
    t0 = osfull_monotonic_ns();
    args[0].bench_out = osfull_bench_unit(0U);
    (void)pthread_barrier_wait(&bar);
    t4_ns = osfull_monotonic_ns() - t0;
    for (uint32_t i = 1U; i < 4U; ++i) {
        CHECK(pthread_join(tids[i - 1U], &ret) == 0 && (intptr_t)ret == 0, 234);
    }
    CHECK(pthread_barrier_destroy(&bar) == 0, 235);
    for (uint32_t i = 0U; i < 4U; ++i) {
        CHECK(args[i].bench_out != 0U, 236);
        par_sum ^= args[i].bench_out;
    }
    CHECK(par_sum == seq_sum && t1_ns > 0U && t4_ns > 0U && t4_ns < t1_ns, 237);

    /* 3. Strict /proc/lockstat v3 zero-BKL and zero-order-violation audit under 4-hart load. */
    {
        int fd = open("/proc/lockstat", O_RDONLY);
        size_t total = 0U;

        CHECK(fd >= 0, 238);
        while (total + 1U < sizeof(m20_lsbuf)) {
            ssize_t n = read(fd, m20_lsbuf + total, sizeof(m20_lsbuf) - 1U - total);

            if (n <= 0) {
                break;
            }
            total += (size_t)n;
        }
        m20_lsbuf[total] = '\0';
        CHECK(close(fd) == 0, 239);
        CHECK(strstr(m20_lsbuf, "kernel\t0\t0\t") != NULL, 240);
        CHECK(strstr(m20_lsbuf, "order_violations 0\n") != NULL, 241);
        CHECK(strstr(m20_lsbuf, "objects\t1\t") != NULL && strstr(m20_lsbuf, "ipc\t4\t") != NULL, 242);
    }
    if (print_metrics) {
        printf(
            "MICROS_M20_BENCH 1h_ms=%lu 4h_ms=%lu speedup_x100=%lu bkl=0 order_violations=0\n",
            (unsigned long)(t1_ns / UINT64_C(1000000)),
            (unsigned long)(t4_ns / UINT64_C(1000000)),
            (unsigned long)((t1_ns * UINT64_C(100)) / t4_ns)
        );
    }
    printf("MICROS_M20_BENCH_PASS async_vfs=senda speedup=4h_lt_1h bkl=0 order_violations=0\n");
    return 0;
}

static int run_boot1(void)
{
    pthread_t threads[3];
    void *rets[3] = {NULL, NULL, NULL};
    uint64_t main_local = 0U;

    CHECK(verify_elf_witness() == 0, 100);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 4L, 101);
    CHECK(run_wide_spawn_exec("boot1") == 0, 102);

    fill_persist_pattern(mfs_expect_buf);
    CHECK(pthread_barrier_init(&smp_barrier, NULL, 4U) == 0, 103);
    CHECK(pthread_create(&threads[0], NULL, worker_smp_compute, NULL) == 0, 104);
    CHECK(pthread_create(&threads[1], NULL, worker_mfs_persist_write, NULL) == 0, 105);
    CHECK(pthread_create(&threads[2], NULL, worker_net_dual_stack, NULL) == 0, 106);

    atomic_fetch_add_explicit(&smp_ready_count, 1U, memory_order_acq_rel);
    (void)pthread_barrier_wait(&smp_barrier);
    for (uint64_t i = 1U; i <= 20000U; ++i) {
        main_local += i;
    }
    CHECK(pthread_mutex_lock(&smp_mutex) == 0, 107);
    smp_accum += main_local;
    CHECK(pthread_mutex_unlock(&smp_mutex) == 0, 108);

    for (size_t i = 0U; i < 3U; ++i) {
        CHECK(pthread_join(threads[i], &rets[i]) == 0, 109 + (int)i);
        CHECK((intptr_t)rets[i] == 0, 112 + (int)i);
    }
    CHECK(pthread_barrier_destroy(&smp_barrier) == 0, 115);
    CHECK(atomic_load_explicit(&smp_ready_count, memory_order_acquire) == 4U, 116);
    CHECK(smp_accum == UINT64_C(400020000), 117);
    CHECK(run_m20_async_vfs_and_lockstat_bench(false) == 0, 243);

    /* XSI _XOPEN_UNIX, runtime POSIX option sysconf() queries, crypt(), ffsl/ffsll, and persistent <ndbm.h> write (Boot 1). */
    CHECK(sysconf(_SC_XOPEN_UNIX) == 1L && sysconf(_SC_XOPEN_VERSION) == 800L && sysconf(_SC_XOPEN_CRYPT) == 1L, 118);
    CHECK(sysconf(_SC_SPAWN) == 202405L && sysconf(_SC_IPV6) == 202405L && sysconf(_SC_RAW_SOCKETS) == 202405L, 118);
    CHECK(ffsl(0x10L) == 5 && ffsll(1LL << 40) == 41, 118);
    CHECK(run_xsi_full_checks() == 0, 118);
    {
        const char *h1 = crypt("micros-pass", "xy");
        CHECK(h1 != NULL && strlen(h1) == 13U && h1[0] == 'x' && h1[1] == 'y', 119);
        const char *h2 = crypt("micros-pass", "$5$salt1$");
        CHECK(h2 != NULL && strncmp(h2, "$5$salt1$", 9U) == 0 && strlen(h2) == 52U, 119);

        DBM *db = dbm_open("/persist/osfull_db", O_RDWR | O_CREAT | O_TRUNC, 0644);
        CHECK(db != NULL, 118);
        datum k1 = {.dptr = (void *)"os", .dsize = 2U};
        datum v1 = {.dptr = (void *)"micros-xsi", .dsize = 10U};
        datum k2 = {.dptr = (void *)"drop", .dsize = 4U};
        datum v2 = {.dptr = (void *)"temp", .dsize = 4U};
        CHECK(dbm_store(db, k1, v1, DBM_INSERT) == 0, 118);
        CHECK(dbm_store(db, k1, v2, DBM_INSERT) == 1, 118);
        CHECK(dbm_store(db, k2, v2, DBM_INSERT) == 0, 118);
        CHECK(dbm_delete(db, k2) == 0, 118);
        CHECK(dbm_error(db) == 0, 118);
        dbm_close(db);
    }
    CHECK(run_rlimit_enforcement_checks() == 0, 179);
    CHECK(run_rv64imac_abi_checks(0) == 0, 188);

    printf("MICROS_OS_FULL_BOOT1_PASS elf_pages=large spawn=28x24 smp=4harts mfs=written net=v4v6dns\n");
    return 0;
}

static int run_boot2(void)
{
    int fd;
    void *mapped;

    CHECK(verify_elf_witness() == 0, 120);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 4L, 121);
    CHECK(
        sysconf(_SC_XOPEN_UNIX) == 1L
        && sysconf(_SC_SPAWN) == 202405L
        && sysconf(_SC_IPV6) == 202405L
        && sysconf(_SC_RAW_SOCKETS) == 202405L,
        121
    );
    CHECK(run_wide_spawn_exec("boot2") == 0, 122);

    fill_persist_pattern(mfs_expect_buf);
    mfs_expect_buf[4000] = 0xeeU;

    fd = open("/persist/osfull.dat", O_RDONLY);
    CHECK(fd >= 0, 123);
    CHECK(read(fd, mfs_io_buf, PERSIST_SIZE) == (ssize_t)PERSIST_SIZE, 124);
    CHECK(memcmp(mfs_io_buf, mfs_expect_buf, PERSIST_SIZE) == 0, 125);
    mapped = mmap(NULL, PERSIST_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(mapped != MAP_FAILED, 126);
    CHECK(memcmp(mapped, mfs_expect_buf, PERSIST_SIZE) == 0, 127);
    CHECK(munmap(mapped, PERSIST_SIZE) == 0, 128);
    CHECK(close(fd) == 0, 129);

    CHECK(run_tcp4_echo("micros-full-os-boot2", "MICROS-FULL-OS-BOOT2") == 0, 130);

    /* Verify persistent MFS <ndbm.h> database survived cold reboot intact! */
    {
        DBM *db = dbm_open("/persist/osfull_db", O_RDONLY, 0644);
        CHECK(db != NULL, 131);
        datum k1 = {.dptr = (void *)"os", .dsize = 2U};
        datum k2 = {.dptr = (void *)"drop", .dsize = 4U};
        datum v1 = dbm_fetch(db, k1);
        CHECK(v1.dptr != NULL && v1.dsize == 10U && memcmp(v1.dptr, "micros-xsi", 10U) == 0, 132);
        datum v2 = dbm_fetch(db, k2);
        CHECK(v2.dptr == NULL, 133);
        datum fk = dbm_firstkey(db);
        CHECK(fk.dptr != NULL && fk.dsize == 2U && memcmp(fk.dptr, "os", 2U) == 0, 134);
        CHECK(dbm_nextkey(db).dptr == NULL, 135);
        dbm_close(db);
    }
    CHECK(run_rlimit_enforcement_checks() == 0, 179);
    CHECK(run_rv64imac_abi_checks(1) == 0, 189);

    printf("MICROS_OS_FULL_BOOT2_PASS persisted=ok net=ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "child") == 0) {
        return verify_child_mode(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "boot1") == 0) {
        return run_boot1();
    }
    if (argc >= 2 && strcmp(argv[1], "bench") == 0) {
        return run_m20_async_vfs_and_lockstat_bench(true);
    }
    if (argc >= 2 && strcmp(argv[1], "boot2") == 0) {
        return run_boot2();
    }
    printf("OS_FULL_PROBE_USAGE\n");
    return 1;
}
