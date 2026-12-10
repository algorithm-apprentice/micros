#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    SMP_HARTS = 4,
    SMP_PINGPONG_ROUNDS = 1000,
    SMP_CONTEND_ITERS = 50000,
    SMP_COW_PAGES = 4,
};

struct smp_shared_page {
    uint32_t arrived;
    uint32_t turn;
    uint32_t total_atomic;
    uint32_t contended_sum;
    uint32_t per_proc_count[SMP_HARTS];
    uint32_t spinner_ready;
    uint32_t sigusr1_seen;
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

int main(void)
{
    struct micros_load_info li;
    pid_t workers[SMP_HARTS - 1];
    pid_t cow_kids[3];
    pid_t spinner;
    uint8_t *cow_buf;
    uint64_t t0;
    uint64_t t1;
    int st = 0;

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
    /*
     * 4000 pure-spin cross-process handoffs without yielding would require ~40s
     * under 10ms single-hart preemption; requiring < 10s proves real multi-hart
     * concurrent U-mode execution across harts.
     */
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
    /* Cross-hart setpriority() while target is spinning in U-mode on another hart. */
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

    if (munmap(g_shm, 4096) != 0) {
        fail_step(20);
    }

    printf("MICROS_SMP_PROBE_PASS\n");
    return 0;
}
