#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

    printf("MICROS_OS_FULL_BOOT1_PASS elf_pages=large spawn=28x24 smp=4harts mfs=written net=v4v6dns\n");
    return 0;
}

static int run_boot2(void)
{
    int fd;
    void *mapped;

    CHECK(verify_elf_witness() == 0, 120);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 4L, 121);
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
    if (argc >= 2 && strcmp(argv[1], "boot2") == 0) {
        return run_boot2();
    }
    printf("OS_FULL_PROBE_USAGE\n");
    return 1;
}
