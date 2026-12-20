#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

enum {
    SMP_HARTS = 4,
    SMP_PINGPONG_ROUNDS = 1000,
    SMP_CONTEND_ITERS = 50000,
    SMP_COW_PAGES = 4,
    SMP_MT_MUTEX_ITERS = 200,
    SMP_MT_BARRIER_ROUNDS = 8,
    SMP_MT_MALLOC_ITERS = 64,
};

struct smp_shared_page {
    uint32_t arrived;
    uint32_t turn;
    uint32_t total_atomic;
    uint32_t contended_sum;
    uint32_t per_proc_count[SMP_HARTS];
    uint32_t spinner_ready;
    uint32_t sigusr1_seen;
    uint32_t mt_kill_ready;
    uint32_t main_ptexit_worker_done;
};

static struct smp_shared_page *g_shm;

static void fail_step(int step)
{
    printf("MICROS_SMP_PROBE_FAIL step=%d errno=%d\n", step, errno);
    _exit(step);
}

static uint64_t monotonic_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static void run_ring_worker(uint32_t id)
{
    __atomic_fetch_add(&g_shm->arrived, 1U, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&g_shm->arrived, __ATOMIC_ACQUIRE) < SMP_HARTS) {
    }

    for (uint32_t round = 0; round < SMP_PINGPONG_ROUNDS; ++round) {
        while (__atomic_load_n(&g_shm->turn, __ATOMIC_ACQUIRE) != id) {
        }
        g_shm->per_proc_count[id] += 1U;
        __atomic_fetch_add(&g_shm->total_atomic, 1U, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_shm->turn, (id + 1U) % SMP_HARTS, __ATOMIC_RELEASE);
    }

    for (uint32_t i = 0; i < SMP_CONTEND_ITERS; ++i) {
        __atomic_fetch_add(&g_shm->contended_sum, 1U, __ATOMIC_RELAXED);
    }
}

static void sigusr1_handler(int sig)
{
    if (sig == SIGUSR1 && g_shm != NULL) {
        __atomic_store_n(&g_shm->sigusr1_seen, 1U, __ATOMIC_RELEASE);
    }
}

/* ---- Section 5: 4-hart parallel pthread spin barrier & ring ping-pong ---- */

static uint32_t pt_arrived;
static uint32_t pt_turn;
static uint32_t pt_total_atomic;
static uint32_t pt_contended_sum;
static uint32_t pt_per_thread_count[SMP_HARTS];

static void run_pthread_ring_body(uint32_t id)
{
    __atomic_fetch_add(&pt_arrived, 1U, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&pt_arrived, __ATOMIC_ACQUIRE) < SMP_HARTS) {
    }

    for (uint32_t round = 0; round < SMP_PINGPONG_ROUNDS; ++round) {
        while (__atomic_load_n(&pt_turn, __ATOMIC_ACQUIRE) != id) {
        }
        pt_per_thread_count[id] += 1U;
        __atomic_fetch_add(&pt_total_atomic, 1U, __ATOMIC_SEQ_CST);
        __atomic_store_n(&pt_turn, (id + 1U) % SMP_HARTS, __ATOMIC_RELEASE);
    }

    for (uint32_t i = 0; i < SMP_CONTEND_ITERS; ++i) {
        __atomic_fetch_add(&pt_contended_sum, 1U, __ATOMIC_RELAXED);
    }
}

static void *pthread_ring_worker(void *arg)
{
    run_pthread_ring_body((uint32_t)(uintptr_t)arg);
    return NULL;
}

/* ---- Section 6: 4-hart futex sync + malloc + concurrent demand-zero faults + VFS ---- */

static pthread_mutex_t mt_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t mt_bar;
static sem_t mt_sem;
static uint32_t mt_mutex_counter;
static uint32_t mt_barrier_serials;
static uint32_t mt_fault_start;
static uint8_t *mt_fault_pages;
static uint32_t mt_worker_errors;

static void *mt_stress_worker(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;

    /* 6a. Contended futex mutex. */
    for (uint32_t i = 0; i < SMP_MT_MUTEX_ITERS; ++i) {
        if (pthread_mutex_lock(&mt_mtx) != 0) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)1;
        }
        ++mt_mutex_counter;
        if (pthread_mutex_unlock(&mt_mtx) != 0) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)2;
        }
    }

    /* 6b. Multi-round futex barrier. */
    for (uint32_t r = 0; r < SMP_MT_BARRIER_ROUNDS; ++r) {
        int brc = pthread_barrier_wait(&mt_bar);

        if (brc == PTHREAD_BARRIER_SERIAL_THREAD) {
            __atomic_fetch_add(&mt_barrier_serials, 1U, __ATOMIC_RELAXED);
        } else if (brc != 0) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)3;
        }
    }

    /* 6c. Concurrent thread-safe malloc/free churn across 4 harts. */
    for (uint32_t i = 0; i < SMP_MT_MALLOC_ITERS; ++i) {
        size_t sz = 32U + ((id * 17U + i * 29U) & 255U);
        uint8_t tag = (uint8_t)(0x20U + id * 16U + (i & 15U));
        uint8_t *blk = (uint8_t *)malloc(sz);

        if (blk == NULL) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)4;
        }
        memset(blk, tag, sz);
        if (blk[0] != tag || blk[sz - 1U] != tag) {
            free(blk);
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)5;
        }
        free(blk);
    }

    /* 6d. Simultaneous demand-zero page faults from 4 sibling threads in ONE process. */
    __atomic_fetch_add(&mt_fault_start, 1U, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&mt_fault_start, __ATOMIC_ACQUIRE) < SMP_HARTS) {
    }
    {
        uint8_t *my_page = mt_fault_pages + (size_t)id * 4096U;
        uint8_t marker = (uint8_t)(0x70U + id);

        my_page[0] = marker;
        my_page[2048] = (uint8_t)(marker ^ 0x55U);
        my_page[4095] = (uint8_t)(marker ^ 0xAAU);
        if (my_page[0] != marker || my_page[4095] != (uint8_t)(marker ^ 0xAAU)) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)6;
        }
    }

    /* 6e. Concurrent VFS stat() + pread() (exercises private bounce-client release!) + PM getpid(). */
    {
        int rfd = open("/sbin/smptest", O_RDONLY);

        if (rfd < 0) {
            __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
            return (void *)7;
        }
        for (uint32_t i = 0; i < 8U; ++i) {
            struct stat st;
            uint8_t elf_magic[4] = {0};

            if (
                stat("/sbin/smptest", &st) != 0
                || st.st_size <= 0
                || pread(rfd, elf_magic, 4U, 0) != 4
                || elf_magic[0] != 0x7f
                || elf_magic[1] != 'E'
                || getpid() <= 0
            ) {
                (void)close(rfd);
                __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
                return (void *)7;
            }
        }
        (void)close(rfd);
    }

    if (sem_post(&mt_sem) != 0) {
        __atomic_fetch_add(&mt_worker_errors, 1U, __ATOMIC_RELAXED);
        return (void *)8;
    }
    return NULL;
}

/* ---- Section 7 helpers: multi-threaded execve, SIGKILL, main pthread_exit ---- */

static uint32_t exec_sibling_beats[2];

static void *exec_spin_worker(void *arg)
{
    uint32_t idx = (uint32_t)(uintptr_t)arg;

    for (;;) {
        __atomic_fetch_add(&exec_sibling_beats[idx], 1U, __ATOMIC_RELAXED);
    }
}

static void *kill_spin_worker(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&g_shm->mt_kill_ready, 1U, __ATOMIC_ACQ_REL);
    for (;;) {
        __asm__ volatile("" ::: "memory");
    }
}

static pthread_mutex_t robust_priv_mtx;
static uint32_t robust_holder_locked;

static void *robust_dead_holder(void *arg)
{
    (void)arg;
    if (pthread_mutex_lock(&robust_priv_mtx) != 0) {
        return (void *)1;
    }
    __atomic_store_n(&robust_holder_locked, 1U, __ATOMIC_RELEASE);
    /* Hold lock briefly so main blocks in futex_wait, then exit without unlocking! */
    {
        struct timespec brief = {.tv_sec = 0, .tv_nsec = 4000000L};

        (void)nanosleep(&brief, NULL);
    }
    return NULL;
}

static void *main_ptexit_worker(void *arg)
{
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 15000000L};

    (void)arg;
    (void)nanosleep(&nap, NULL);
    __atomic_store_n(&g_shm->main_ptexit_worker_done, 1U, __ATOMIC_RELEASE);
    return NULL;
}

static void run_pthread_smp_tests(void)
{
    pthread_t th[SMP_HARTS - 1];
    uint64_t t0;
    uint64_t t1;
    void *ret = NULL;

    /* 5. True 4-hart parallel pthread spin barrier + 4000-handoff ring + 200k amoadd. */
    pt_arrived = 0U;
    pt_turn = 0U;
    pt_total_atomic = 0U;
    pt_contended_sum = 0U;
    memset(pt_per_thread_count, 0, sizeof(pt_per_thread_count));

    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        if (pthread_create(&th[k - 1], NULL, pthread_ring_worker, (void *)(uintptr_t)k) != 0) {
            fail_step(30);
        }
    }
    t0 = monotonic_ns();
    run_pthread_ring_body(0U);
    t1 = monotonic_ns();
    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        if (pthread_join(th[k - 1], &ret) != 0 || ret != NULL) {
            fail_step(31);
        }
    }
    if (
        __atomic_load_n(&pt_arrived, __ATOMIC_ACQUIRE) != SMP_HARTS
        || __atomic_load_n(&pt_total_atomic, __ATOMIC_ACQUIRE) != SMP_HARTS * SMP_PINGPONG_ROUNDS
        || __atomic_load_n(&pt_contended_sum, __ATOMIC_ACQUIRE) != SMP_HARTS * SMP_CONTEND_ITERS
    ) {
        fail_step(32);
    }
    for (uint32_t k = 0; k < SMP_HARTS; ++k) {
        if (pt_per_thread_count[k] != SMP_PINGPONG_ROUNDS) {
            fail_step(33);
        }
    }
    if (t1 < t0 || (t1 - t0) > UINT64_C(10000000000)) {
        fail_step(34);
    }

    /* 6. 4-hart futex mutex/barrier/sem + malloc + concurrent page faults + VFS. */
    mt_mutex_counter = 0U;
    mt_barrier_serials = 0U;
    mt_fault_start = 0U;
    mt_worker_errors = 0U;
    mt_fault_pages = (uint8_t *)mmap(
        NULL, SMP_HARTS * 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (mt_fault_pages == MAP_FAILED) {
        fail_step(35);
    }
    if (pthread_barrier_init(&mt_bar, NULL, SMP_HARTS) != 0 || sem_init(&mt_sem, 0, 0) != 0) {
        fail_step(36);
    }
    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        if (pthread_create(&th[k - 1], NULL, mt_stress_worker, (void *)(uintptr_t)k) != 0) {
            fail_step(37);
        }
    }
    if (mt_stress_worker((void *)(uintptr_t)0) != NULL) {
        fail_step(38);
    }
    for (uint32_t k = 0; k < SMP_HARTS; ++k) {
        if (sem_wait(&mt_sem) != 0) {
            fail_step(39);
        }
    }
    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        if (pthread_join(th[k - 1], &ret) != 0 || ret != NULL) {
            fail_step(40);
        }
    }
    if (
        mt_worker_errors != 0U
        || mt_mutex_counter != SMP_HARTS * SMP_MT_MUTEX_ITERS
        || mt_barrier_serials != SMP_MT_BARRIER_ROUNDS
    ) {
        fail_step(41);
    }
    for (uint32_t k = 0; k < SMP_HARTS; ++k) {
        uint8_t marker = (uint8_t)(0x70U + k);

        if (mt_fault_pages[(size_t)k * 4096U] != marker
            || mt_fault_pages[(size_t)k * 4096U + 4095U] != (uint8_t)(marker ^ 0xAAU)) {
            fail_step(42);
        }
    }
    if (
        pthread_barrier_destroy(&mt_bar) != 0
        || sem_destroy(&mt_sem) != 0
        || munmap(mt_fault_pages, SMP_HARTS * 4096U) != 0
    ) {
        fail_step(43);
    }

    /* 7a. Multi-threaded execve: failed ENOENT preserves siblings; successful exec terminates them. */
    {
        int pfd[2];
        pid_t pid;
        int st = 0;
        char buf[32];
        ssize_t n;

        if (pipe(pfd) != 0) {
            fail_step(44);
        }
        pid = fork();
        if (pid < 0) {
            fail_step(45);
        }
        if (pid == 0) {
            pthread_t s1, s2;
            char *bad_argv[2] = {"bad", NULL};
            char *good_argv[3] = {"smptest", "--exec-ok", NULL};

            (void)close(pfd[0]);
            if (dup2(pfd[1], STDOUT_FILENO) < 0) {
                _exit(61);
            }
            (void)close(pfd[1]);
            exec_sibling_beats[0] = 0U;
            exec_sibling_beats[1] = 0U;
            if (pthread_create(&s1, NULL, exec_spin_worker, (void *)0) != 0
                || pthread_create(&s2, NULL, exec_spin_worker, (void *)1) != 0) {
                _exit(62);
            }
            while (__atomic_load_n(&exec_sibling_beats[0], __ATOMIC_RELAXED) == 0U
                   || __atomic_load_n(&exec_sibling_beats[1], __ATOMIC_RELAXED) == 0U) {
            }
            errno = 0;
            if (execve("/nonexistent-smp-mt", bad_argv, environ) != -1 || errno != ENOENT) {
                _exit(63);
            }
            /* Both spinning siblings MUST still be alive after failed execve()! */
            uint32_t b0 = __atomic_load_n(&exec_sibling_beats[0], __ATOMIC_RELAXED);
            uint32_t b1 = __atomic_load_n(&exec_sibling_beats[1], __ATOMIC_RELAXED);

            while (__atomic_load_n(&exec_sibling_beats[0], __ATOMIC_RELAXED) == b0
                   || __atomic_load_n(&exec_sibling_beats[1], __ATOMIC_RELAXED) == b1) {
            }
            (void)execve("/sbin/smptest", good_argv, environ);
            _exit(100 + errno);
        }
        (void)close(pfd[1]);
        memset(buf, 0, sizeof(buf));
        n = 0;
        while ((size_t)n < sizeof(buf) - 1U) {
            ssize_t r = read(pfd[0], buf + n, sizeof(buf) - 1U - (size_t)n);

            if (r <= 0) {
                break;
            }
            n += r;
        }
        (void)close(pfd[0]);
        if (
            waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0
            || n < 14 || memcmp(buf, "SMP_MT_EXEC_OK", 14) != 0
        ) {
            fail_step(46);
        }
    }

    /* 7b. Multi-threaded setpriority() + SIGKILL teardown across 4 hot spinning threads. */
    {
        pid_t pid;
        int st = 0;

        __atomic_store_n(&g_shm->mt_kill_ready, 0U, __ATOMIC_RELEASE);
        pid = fork();
        if (pid < 0) {
            fail_step(47);
        }
        if (pid == 0) {
            pthread_t k1, k2, k3;

            if (pthread_create(&k1, NULL, kill_spin_worker, NULL) != 0
                || pthread_create(&k2, NULL, kill_spin_worker, NULL) != 0
                || pthread_create(&k3, NULL, kill_spin_worker, NULL) != 0) {
                _exit(71);
            }
            kill_spin_worker(NULL);
            _exit(72);
        }
        while (__atomic_load_n(&g_shm->mt_kill_ready, __ATOMIC_ACQUIRE) < SMP_HARTS) {
        }
        if (setpriority(PRIO_PROCESS, (id_t)pid, 6) != 0
            || (errno = 0, getpriority(PRIO_PROCESS, (id_t)pid) != 6 || errno != 0)) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &st, 0);
            fail_step(48);
        }
        if (kill(pid, SIGKILL) != 0
            || waitpid(pid, &st, 0) != pid
            || !WIFSIGNALED(st)
            || WTERMSIG(st) != SIGKILL) {
            fail_step(49);
        }
    }

    /* 7c. Main thread calls pthread_exit() while detached worker finishes and exits process. */
    {
        pid_t pid;
        int st = 0;

        __atomic_store_n(&g_shm->main_ptexit_worker_done, 0U, __ATOMIC_RELEASE);
        pid = fork();
        if (pid < 0) {
            fail_step(50);
        }
        if (pid == 0) {
            pthread_t w;
            pthread_attr_t attr;

            if (pthread_attr_init(&attr) != 0
                || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0
                || pthread_create(&w, &attr, main_ptexit_worker, NULL) != 0
                || pthread_attr_destroy(&attr) != 0) {
                _exit(81);
            }
            pthread_exit(NULL);
        }
        if (
            waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0
            || __atomic_load_n(&g_shm->main_ptexit_worker_done, __ATOMIC_ACQUIRE) != 1U
        ) {
            fail_step(51);
        }
    }

    /* 7d. Process-private PTHREAD_MUTEX_ROBUST wakes blocked waiter with EOWNERDEAD on owner exit. */
    {
        pthread_mutexattr_t rma;
        pthread_t rth;
        void *rret = NULL;

        robust_holder_locked = 0U;
        if (
            pthread_mutexattr_init(&rma) != 0
            || pthread_mutexattr_setrobust(&rma, PTHREAD_MUTEX_ROBUST) != 0
            || pthread_mutex_init(&robust_priv_mtx, &rma) != 0
            || pthread_mutexattr_destroy(&rma) != 0
            || pthread_create(&rth, NULL, robust_dead_holder, NULL) != 0
        ) {
            fail_step(52);
        }
        while (__atomic_load_n(&robust_holder_locked, __ATOMIC_ACQUIRE) == 0U) {
            sched_yield();
        }
        if (
            pthread_mutex_lock(&robust_priv_mtx) != EOWNERDEAD
            || pthread_mutex_consistent(&robust_priv_mtx) != 0
            || pthread_mutex_unlock(&robust_priv_mtx) != 0
            || pthread_join(rth, &rret) != 0
            || rret != NULL
            || pthread_mutex_destroy(&robust_priv_mtx) != 0
        ) {
            fail_step(53);
        }
    }
}

static uint64_t bench_cpu_unit(uint32_t worker_id)
{
    uint64_t x = UINT64_C(0x9e3779b97f4a7c15) ^ ((uint64_t)worker_id + 1U);

    for (uint32_t k = 0U; k < 20000000U; ++k) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x += k + 1U;
    }
    return x | 1U;
}

static uint64_t thread_cpu_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

struct smp_bench_arg {
    pthread_barrier_t *barrier;
    uint32_t id;
    uint64_t result;
    uint64_t start_ns;
    uint64_t end_ns;
    uint64_t cpu_ns;
};

static void *smp_bench_thread(void *raw)
{
    struct smp_bench_arg *arg = (struct smp_bench_arg *)raw;
    uint64_t c0;

    (void)pthread_barrier_wait(arg->barrier);
    arg->start_ns = monotonic_ns();
    c0 = thread_cpu_ns();
    arg->result = bench_cpu_unit(arg->id);
    arg->cpu_ns = thread_cpu_ns() - c0;
    arg->end_ns = monotonic_ns();
    (void)pthread_barrier_wait(arg->barrier);
    return NULL;
}

static void run_smp_throughput_benchmark(void)
{
    pthread_barrier_t bar;
    pthread_t tids[SMP_HARTS - 1];
    struct smp_bench_arg args[SMP_HARTS];
    uint64_t seq_sum = 0U;
    uint64_t par_sum = 0U;
    uint64_t t0;
    uint64_t t1_ns;
    uint64_t t4_ns;
    uint64_t c0;

    /* 1-hart sequential baseline (4 work units on 1 thread). */
    t0 = monotonic_ns();
    for (uint32_t i = 0U; i < SMP_HARTS; ++i) {
        uint64_t r = bench_cpu_unit(i);

        if (r == 0U) {
            fail_step(80);
        }
        seq_sum ^= r;
    }
    t1_ns = monotonic_ns() - t0;

    /* 4-hart parallel execution (same 4 work units across 4 threads behind barrier). */
    if (pthread_barrier_init(&bar, NULL, SMP_HARTS) != 0) {
        fail_step(81);
    }
    for (uint32_t i = 0U; i < SMP_HARTS; ++i) {
        args[i].barrier = &bar;
        args[i].id = i;
        args[i].result = 0U;
        args[i].start_ns = 0U;
        args[i].end_ns = 0U;
        args[i].cpu_ns = 0U;
    }
    for (uint32_t i = 1U; i < SMP_HARTS; ++i) {
        if (pthread_create(&tids[i - 1U], NULL, smp_bench_thread, &args[i]) != 0) {
            fail_step(82);
        }
    }
    (void)pthread_barrier_wait(&bar);
    t0 = monotonic_ns();
    args[0].start_ns = t0;
    c0 = thread_cpu_ns();
    args[0].result = bench_cpu_unit(0U);
    args[0].cpu_ns = thread_cpu_ns() - c0;
    args[0].end_ns = monotonic_ns();
    (void)pthread_barrier_wait(&bar);
    t4_ns = monotonic_ns() - t0;
    for (uint32_t i = 1U; i < SMP_HARTS; ++i) {
        if (pthread_join(tids[i - 1U], NULL) != 0) {
            fail_step(83);
        }
    }
    (void)pthread_barrier_destroy(&bar);

    for (uint32_t i = 0U; i < SMP_HARTS; ++i) {
        if (args[i].result == 0U) {
            fail_step(84);
        }
        par_sum ^= args[i].result;
    }
    if (par_sum != seq_sum || t1_ns == 0U || t4_ns == 0U || t4_ns >= t1_ns) {
        printf(
            "MICROS_SMP_BENCH_DEBUG seq=%lu par=%lu t1_ms=%lu t4_ms=%lu\n",
            (unsigned long)seq_sum,
            (unsigned long)par_sum,
            (unsigned long)(t1_ns / 1000000U),
            (unsigned long)(t4_ns / 1000000U)
        );
        for (uint32_t i = 0U; i < SMP_HARTS; ++i) {
            printf(
                "  w%u: start=+%lu ms end=+%lu ms wall=%lu ms cpu=%lu ms\n",
                i,
                (unsigned long)((args[i].start_ns >= t0 ? args[i].start_ns - t0 : 0U) / 1000000U),
                (unsigned long)((args[i].end_ns >= t0 ? args[i].end_ns - t0 : 0U) / 1000000U),
                (unsigned long)((args[i].end_ns >= args[i].start_ns ? args[i].end_ns - args[i].start_ns : 0U) / 1000000U),
                (unsigned long)(args[i].cpu_ns / 1000000U)
            );
        }
        fail_step(85);
    }
}

int main(int argc, char *argv[])
{
    struct micros_load_info li;
    pid_t workers[SMP_HARTS - 1];
    pid_t cow_kids[3];
    pid_t spinner;
    uint8_t *cow_buf;
    uint64_t t0;
    uint64_t t1;
    int st = 0;

    if (argc == 2 && strcmp(argv[1], "--exec-ok") == 0) {
        if (write(STDOUT_FILENO, "SMP_MT_EXEC_OK\n", 15) != 15) {
            return 2;
        }
        return 0;
    }

    /* 1. Verify 4 online harts via sysconf() and getloadinfo(). */
    if (sysconf(_SC_NPROCESSORS_CONF) != SMP_HARTS) {
        fail_step(1);
    }
    if (sysconf(_SC_NPROCESSORS_ONLN) != SMP_HARTS) {
        fail_step(2);
    }
    if (getloadinfo(&li) != 0 || li.online_harts != SMP_HARTS) {
        fail_step(3);
    }

    /* 2. True 4-hart parallel atomic barrier, 4000-handoff spin ping-pong, and 200k amoadd contention. */
    g_shm = (struct smp_shared_page *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0
    );
    if (g_shm == MAP_FAILED) {
        fail_step(4);
    }
    memset(g_shm, 0, sizeof(*g_shm));

    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        pid_t pid = fork();

        if (pid < 0) {
            fail_step(5);
        }
        if (pid == 0) {
            run_ring_worker(k);
            _exit(0);
        }
        workers[k - 1] = pid;
    }

    t0 = monotonic_ns();
    run_ring_worker(0);
    t1 = monotonic_ns();

    for (uint32_t k = 1; k < SMP_HARTS; ++k) {
        if (waitpid(workers[k - 1], &st, 0) != workers[k - 1] || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fail_step(6);
        }
    }

    if (
        __atomic_load_n(&g_shm->arrived, __ATOMIC_ACQUIRE) != SMP_HARTS
        || __atomic_load_n(&g_shm->total_atomic, __ATOMIC_ACQUIRE) != SMP_HARTS * SMP_PINGPONG_ROUNDS
        || __atomic_load_n(&g_shm->contended_sum, __ATOMIC_ACQUIRE) != SMP_HARTS * SMP_CONTEND_ITERS
    ) {
        fail_step(7);
    }
    for (uint32_t k = 0; k < SMP_HARTS; ++k) {
        if (g_shm->per_proc_count[k] != SMP_PINGPONG_ROUNDS) {
            fail_step(8);
        }
    }
    if (t1 < t0 || (t1 - t0) > UINT64_C(10000000000)) {
        fail_step(9);
    }

    /* 3. Concurrent fork() + COW store-fault + mprotect() remote Sv39 TLB shootdown across harts. */
    cow_buf = (uint8_t *)mmap(
        NULL, SMP_COW_PAGES * 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (cow_buf == MAP_FAILED) {
        fail_step(10);
    }
    memset(cow_buf, 0xA5, SMP_COW_PAGES * 4096U);

    for (int k = 0; k < 3; ++k) {
        pid_t pid = fork();

        if (pid < 0) {
            fail_step(11);
        }
        if (pid == 0) {
            uint8_t tag = (uint8_t)(0x41 + k);

            for (size_t p = 0; p < SMP_COW_PAGES; ++p) {
                if (cow_buf[p * 4096U] != 0xA5) {
                    _exit(21);
                }
                cow_buf[p * 4096U] = tag;
                cow_buf[p * 4096U + 4095U] = (uint8_t)(tag ^ 0xFF);
            }
            if (mprotect(cow_buf, SMP_COW_PAGES * 4096U, PROT_READ) != 0) {
                _exit(22);
            }
            for (size_t p = 0; p < SMP_COW_PAGES; ++p) {
                if (cow_buf[p * 4096U] != tag || cow_buf[p * 4096U + 4095U] != (uint8_t)(tag ^ 0xFF)) {
                    _exit(23);
                }
            }
            if (mprotect(cow_buf, SMP_COW_PAGES * 4096U, PROT_READ | PROT_WRITE) != 0) {
                _exit(24);
            }
            cow_buf[0] = (uint8_t)(tag + 1);
            if (cow_buf[0] != (uint8_t)(tag + 1)) {
                _exit(25);
            }
            _exit(0x30 + k);
        }
        cow_kids[k] = pid;
    }

    for (int k = 0; k < 3; ++k) {
        if (waitpid(cow_kids[k], &st, 0) != cow_kids[k] || !WIFEXITED(st) || WEXITSTATUS(st) != 0x30 + k) {
            fail_step(12);
        }
    }
    for (size_t p = 0; p < SMP_COW_PAGES; ++p) {
        if (cow_buf[p * 4096U] != 0xA5 || cow_buf[p * 4096U + 4095U] != 0xA5) {
            fail_step(13);
        }
    }
    if (munmap(cow_buf, SMP_COW_PAGES * 4096U) != 0) {
        fail_step(14);
    }

    /* 4. Cross-hart async SIGUSR1 delivery & SIGKILL quiescing of a hot U-mode spinner. */
    spinner = fork();
    if (spinner < 0) {
        fail_step(15);
    }
    if (spinner == 0) {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = sigusr1_handler;
        if (sigaction(SIGUSR1, &sa, NULL) != 0) {
            _exit(41);
        }
        __atomic_store_n(&g_shm->spinner_ready, 1U, __ATOMIC_RELEASE);
        for (;;) {
            __asm__ volatile("" ::: "memory");
        }
    }
    while (__atomic_load_n(&g_shm->spinner_ready, __ATOMIC_ACQUIRE) == 0U) {
    }
    if (setpriority(PRIO_PROCESS, (id_t)spinner, 5) != 0) {
        (void)kill(spinner, SIGKILL);
        (void)waitpid(spinner, &st, 0);
        fail_step(21);
    }
    errno = 0;
    if (getpriority(PRIO_PROCESS, (id_t)spinner) != 5 || errno != 0) {
        (void)kill(spinner, SIGKILL);
        (void)waitpid(spinner, &st, 0);
        fail_step(22);
    }
    if (kill(spinner, SIGUSR1) != 0) {
        fail_step(16);
    }
    {
        uint64_t deadline = monotonic_ns() + UINT64_C(5000000000);

        while (__atomic_load_n(&g_shm->sigusr1_seen, __ATOMIC_ACQUIRE) == 0U) {
            if (monotonic_ns() >= deadline) {
                (void)kill(spinner, SIGKILL);
                (void)waitpid(spinner, &st, 0);
                fail_step(17);
            }
        }
    }
    if (kill(spinner, SIGKILL) != 0) {
        fail_step(18);
    }
    if (waitpid(spinner, &st, 0) != spinner || !WIFSIGNALED(st) || WTERMSIG(st) != SIGKILL) {
        fail_step(19);
    }

    /* 5-7. True 1:1 4-hart parallel pthreads, futexes, concurrent faults/malloc/VFS, exec/kill/exit. */
    run_pthread_smp_tests();

    /* 8. Milestone 20.3: deterministic 1-hart vs 4-hart parallel throughput benchmark. */
    run_smp_throughput_benchmark();

    if (munmap(g_shm, 4096) != 0) {
        fail_step(20);
    }

    printf("MICROS_SMP_PROBE_PASS\n");
    return 0;
}
