#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fail_step;
#define PFAIL(code) do { fail_step = (code); return 0; } while (0)

/* ---- 1. Lifecycle, custom stack, detached reaping, errno isolation ---- */

static volatile int detached_ran;

static void *detached_worker(void *arg)
{
    detached_ran = (int)(intptr_t)arg;
    sched_yield();
    pthread_exit(NULL);
    return NULL;
}

struct errno_arg {
    int want;
    int ok;
};

static void *errno_worker(void *arg)
{
    struct errno_arg *a = (struct errno_arg *)arg;

    errno = a->want;
    for (int i = 0; i < 4; ++i) {
        sched_yield();
        if (errno != a->want) {
            a->ok = 0;
            return (void *)(intptr_t)1;
        }
    }
    a->ok = 1;
    return (void *)(intptr_t)a->want;
}

static int check_lifecycle_and_errno(void)
{
    pthread_t self = pthread_self();
    pthread_t t1;
    pthread_t t2;
    pthread_t td;
    pthread_attr_t attr;
    void *ret = NULL;
    struct errno_arg a1 = {.want = ENOENT, .ok = 0};
    struct errno_arg a2 = {.want = EBADF, .ok = 0};
    void *custom_stack_buf = malloc(12288);
    void *saddr = NULL;
    size_t ssz = 0;
    size_t gsz = 0;
    int dstate = -1;

    if (custom_stack_buf == NULL) PFAIL(1);
    if (!pthread_equal(self, pthread_self())) PFAIL(1);
    if (pthread_join(self, NULL) != EDEADLK) PFAIL(2);
    if (pthread_join((pthread_t)0x7777, NULL) != ESRCH) PFAIL(3);

    if (pthread_attr_init(&attr) != 0
        || pthread_attr_setstack(&attr, custom_stack_buf, 12288) != 0
        || pthread_attr_getstack(&attr, &saddr, &ssz) != 0
        || saddr != custom_stack_buf || ssz != 12288
        || pthread_attr_setguardsize(&attr, 4096) != 0
        || pthread_attr_getguardsize(&attr, &gsz) != 0 || gsz != 4096) {
        free(custom_stack_buf);
        PFAIL(4);
    }
    if (pthread_create(&t1, &attr, errno_worker, &a1) != 0) {
        free(custom_stack_buf);
        PFAIL(5);
    }
    if (pthread_attr_destroy(&attr) != 0) PFAIL(6);
    if (pthread_create(&t2, NULL, errno_worker, &a2) != 0) PFAIL(7);

    errno = EACCES;
    sched_yield();
    if (errno != EACCES) PFAIL(8);

    if (pthread_join(t1, &ret) != 0 || ret != (void *)(intptr_t)ENOENT || !a1.ok) PFAIL(9);
    free(custom_stack_buf);
    if (pthread_join(t2, &ret) != 0 || ret != (void *)(intptr_t)EBADF || !a2.ok) PFAIL(10);
    if (pthread_join(t1, NULL) != ESRCH) PFAIL(11);

    /* Detached thread reaping. */
    detached_ran = 0;
    if (pthread_attr_init(&attr) != 0
        || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0
        || pthread_attr_getdetachstate(&attr, &dstate) != 0
        || dstate != PTHREAD_CREATE_DETACHED
        || pthread_create(&td, &attr, detached_worker, (void *)(intptr_t)42) != 0
        || pthread_attr_destroy(&attr) != 0) {
        PFAIL(12);
    }
    if (pthread_join(td, NULL) != EINVAL) PFAIL(13);
    while (detached_ran != 42) {
        sched_yield();
    }
    sched_yield();

    /* Detaching an already-exited joinable thread frees its slot & stack immediately. */
    detached_ran = 0;
    if (pthread_create(&td, NULL, detached_worker, (void *)(intptr_t)43) != 0) PFAIL(14);
    while (__atomic_load_n(&detached_ran, __ATOMIC_ACQUIRE) != 43) {
        sched_yield();
    }
    {
        struct timespec brief = {.tv_sec = 0, .tv_nsec = 5000000L};

        (void)nanosleep(&brief, NULL);
    }
    if (pthread_detach(td) != 0) PFAIL(15);
    {
        int jrc = pthread_join(td, NULL);

        if (jrc != ESRCH && jrc != EINVAL) PFAIL(15);
    }
    return 1;
}

/* ---- 2. pthread_once + TLS keys & multi-pass destructors ---- */

static pthread_once_t test_once = PTHREAD_ONCE_INIT;
static int once_runs;
static pthread_key_t tls_key;
static int tls_dtor_calls;

static void once_init_fn(void)
{
    ++once_runs;
    sched_yield();
}

static void tls_destructor(void *val)
{
    intptr_t v = (intptr_t)val;

    __atomic_fetch_add(&tls_dtor_calls, 1, __ATOMIC_ACQ_REL);
    if (v > 0 && v < 100) {
        (void)pthread_setspecific(tls_key, (void *)(v + 100));
    }
}

static void *once_tls_worker(void *arg)
{
    intptr_t id = (intptr_t)arg;

    if (pthread_once(&test_once, once_init_fn) != 0) {
        return (void *)1;
    }
    if (pthread_setspecific(tls_key, (void *)id) != 0) {
        return (void *)2;
    }
    sched_yield();
    if (pthread_getspecific(tls_key) != (void *)id) {
        return (void *)3;
    }
    return NULL;
}

static int check_once_and_tls(void)
{
    pthread_t th[3];
    void *ret = NULL;

    once_runs = 0;
    tls_dtor_calls = 0;
    if (pthread_key_create(&tls_key, tls_destructor) != 0) PFAIL(20);
    for (int i = 0; i < 3; ++i) {
        if (pthread_create(&th[i], NULL, once_tls_worker, (void *)(intptr_t)(i + 1)) != 0) {
            PFAIL(21);
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (pthread_join(th[i], &ret) != 0 || ret != NULL) PFAIL(22);
    }
    if (once_runs != 1 || tls_dtor_calls != 6) PFAIL(23);
    if (pthread_key_delete(tls_key) != 0) PFAIL(24);
    return 1;
}

/* ---- 3. Mutexes (NORMAL/ERRORCHECK/RECURSIVE/timed) + Condvars + PTHREAD_PROCESS_SHARED ---- */

static pthread_mutex_t ring_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ring_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t ring_not_full = PTHREAD_COND_INITIALIZER;
static int ring_buf[4];
static int ring_head;
static int ring_tail;
static int ring_count;
static int ring_done;
static int ring_sum;

static void *ring_consumer(void *arg)
{
    (void)arg;
    for (;;) {
        if (pthread_mutex_lock(&ring_mtx) != 0) {
            return (void *)1;
        }
        while (ring_count == 0 && !ring_done) {
            if (pthread_cond_wait(&ring_not_empty, &ring_mtx) != 0) {
                (void)pthread_mutex_unlock(&ring_mtx);
                return (void *)2;
            }
        }
        if (ring_count == 0 && ring_done) {
            (void)pthread_mutex_unlock(&ring_mtx);
            return NULL;
        }
        int item = ring_buf[ring_head];
        ring_head = (ring_head + 1) & 3;
        --ring_count;
        ring_sum += item;
        (void)pthread_cond_signal(&ring_not_full);
        (void)pthread_mutex_unlock(&ring_mtx);
        sched_yield();
    }
}

static int check_mutex_cond_and_pshared(void)
{
    /* ERRORCHECK & RECURSIVE & timedlock/cond_clockwait ETIMEDOUT. */
    pthread_mutexattr_t ma;
    pthread_mutex_t m;
    pthread_condattr_t ca;
    pthread_cond_t c;
    struct timespec ts;

    if (pthread_mutexattr_init(&ma) != 0
        || pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK) != 0
        || pthread_mutex_init(&m, &ma) != 0
        || pthread_mutex_lock(&m) != 0
        || pthread_mutex_lock(&m) != EDEADLK
        || pthread_mutex_trylock(&m) != EBUSY
        || pthread_mutex_unlock(&m) != 0
        || pthread_mutex_unlock(&m) != EPERM
        || pthread_mutex_destroy(&m) != 0) {
        PFAIL(30);
    }
    if (pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE) != 0
        || pthread_mutex_init(&m, &ma) != 0
        || pthread_mutex_lock(&m) != 0
        || pthread_mutex_lock(&m) != 0
        || pthread_mutex_unlock(&m) != 0
        || pthread_mutex_destroy(&m) != EBUSY
        || pthread_mutex_unlock(&m) != 0
        || pthread_mutex_destroy(&m) != 0
        || pthread_mutexattr_destroy(&ma) != 0) {
        PFAIL(31);
    }
    if (pthread_mutex_init(&m, NULL) != 0
        || pthread_condattr_init(&ca) != 0
        || pthread_condattr_setclock(&ca, CLOCK_MONOTONIC) != 0
        || pthread_cond_init(&c, &ca) != 0
        || pthread_condattr_destroy(&ca) != 0
        || clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        PFAIL(32);
    }
    ts.tv_nsec += 3000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ++ts.tv_sec;
    }
    if (pthread_mutex_lock(&m) != 0
        || pthread_mutex_clocklock(&m, CLOCK_MONOTONIC, &ts) != ETIMEDOUT
        || pthread_cond_timedwait(&c, &m, &ts) != ETIMEDOUT
        || pthread_mutex_unlock(&m) != 0
        || pthread_cond_destroy(&c) != 0
        || pthread_mutex_destroy(&m) != 0) {
        PFAIL(33);
    }

    /* Multi-thread producer/2-consumer ring buffer with signal + broadcast. */
    pthread_t c1, c2;
    void *ret = NULL;

    ring_head = ring_tail = ring_count = ring_done = ring_sum = 0;
    if (pthread_create(&c1, NULL, ring_consumer, NULL) != 0
        || pthread_create(&c2, NULL, ring_consumer, NULL) != 0) {
        PFAIL(34);
    }
    for (int v = 1; v <= 12; ++v) {
        if (pthread_mutex_lock(&ring_mtx) != 0) PFAIL(35);
        while (ring_count == 4) {
            if (pthread_cond_wait(&ring_not_full, &ring_mtx) != 0) PFAIL(35);
        }
        ring_buf[ring_tail] = v;
        ring_tail = (ring_tail + 1) & 3;
        ++ring_count;
        (void)pthread_cond_signal(&ring_not_empty);
        (void)pthread_mutex_unlock(&ring_mtx);
    }
    if (pthread_mutex_lock(&ring_mtx) != 0) PFAIL(36);
    ring_done = 1;
    (void)pthread_cond_broadcast(&ring_not_empty);
    (void)pthread_mutex_unlock(&ring_mtx);
    if (pthread_join(c1, &ret) != 0 || ret != NULL
        || pthread_join(c2, &ret) != 0 || ret != NULL
        || ring_sum != 78) {
        PFAIL(37);
    }

    /* Cross-process PTHREAD_PROCESS_SHARED mutex + condvar in MAP_SHARED across fork()! */
    struct pshared_box {
        pthread_mutex_t mtx;
        pthread_cond_t cv;
        int ready;
        char msg[16];
    } *box = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int pstep = 0;
    pid_t pid;
    int status = 0;

    if (box == MAP_FAILED) PFAIL(38);
    if (pthread_mutexattr_init(&ma) != 0
        || pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED) != 0
        || pthread_mutex_init(&box->mtx, &ma) != 0
        || pthread_mutexattr_destroy(&ma) != 0
        || pthread_condattr_init(&ca) != 0
        || pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED) != 0
        || pthread_cond_init(&box->cv, &ca) != 0
        || pthread_condattr_destroy(&ca) != 0) {
        pstep = 39;
        goto pshared_out;
    }
    box->ready = 0;
    pid = fork();
    if (pid < 0) {
        pstep = 40;
        goto pshared_out;
    }
    if (pid == 0) {
        struct timespec nap = {.tv_sec = 0, .tv_nsec = 4000000L};
        (void)nanosleep(&nap, NULL);
        if (pthread_mutex_lock(&box->mtx) != 0) _exit(71);
        memcpy(box->msg, "PSHARED_OK", 11);
        box->ready = 1;
        (void)pthread_cond_signal(&box->cv);
        if (pthread_mutex_unlock(&box->mtx) != 0) _exit(72);
        _exit(0);
    }
    if (pthread_mutex_lock(&box->mtx) != 0) { pstep = 41; goto pshared_out; }
    while (!box->ready) {
        if (pthread_cond_wait(&box->cv, &box->mtx) != 0) {
            (void)pthread_mutex_unlock(&box->mtx);
            pstep = 42;
            goto pshared_out;
        }
    }
    if (strcmp(box->msg, "PSHARED_OK") != 0 || pthread_mutex_unlock(&box->mtx) != 0
        || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0
        || pthread_cond_destroy(&box->cv) != 0 || pthread_mutex_destroy(&box->mtx) != 0) {
        pstep = 43;
    }
pshared_out:
    if (munmap(box, 4096) != 0 && pstep == 0) pstep = 44;
    if (pstep != 0) PFAIL(pstep);
    return 1;
}

/* ---- 4. RWLock, Reusable Barrier, Spinlock ---- */

static pthread_rwlock_t test_rw = PTHREAD_RWLOCK_INITIALIZER;
static int rw_active_readers;
static int rw_max_overlap;
static int rw_writer_saw_zero;

static void *rw_reader(void *arg)
{
    (void)arg;
    if (pthread_rwlock_rdlock(&test_rw) != 0) return (void *)1;
    int cur = __atomic_add_fetch(&rw_active_readers, 1, __ATOMIC_ACQ_REL);
    int prev = __atomic_load_n(&rw_max_overlap, __ATOMIC_ACQUIRE);

    while (cur > prev
           && !__atomic_compare_exchange_n(
                  &rw_max_overlap, &prev, cur, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
              )) {
    }
    /* Hold read lock until both concurrent readers have overlapped. */
    while (__atomic_load_n(&rw_max_overlap, __ATOMIC_ACQUIRE) < 2) {
        sched_yield();
    }
    __atomic_sub_fetch(&rw_active_readers, 1, __ATOMIC_ACQ_REL);
    if (pthread_rwlock_unlock(&test_rw) != 0) return (void *)2;
    return NULL;
}

static void *rw_writer(void *arg)
{
    (void)arg;
    while (__atomic_load_n(&rw_max_overlap, __ATOMIC_ACQUIRE) < 2) {
        sched_yield();
    }
    if (pthread_rwlock_wrlock(&test_rw) != 0) return (void *)1;
    __atomic_store_n(
        &rw_writer_saw_zero,
        __atomic_load_n(&rw_active_readers, __ATOMIC_ACQUIRE) == 0 ? 1 : 0,
        __ATOMIC_RELEASE
    );
    if (pthread_rwlock_unlock(&test_rw) != 0) return (void *)2;
    return NULL;
}

static pthread_barrier_t test_bar;
static int bar_serial_count;
static int bar_rounds_done;

static void *barrier_worker(void *arg)
{
    (void)arg;
    for (int r = 0; r < 3; ++r) {
        int rc = pthread_barrier_wait(&test_bar);

        if (rc == PTHREAD_BARRIER_SERIAL_THREAD) {
            __atomic_fetch_add(&bar_serial_count, 1, __ATOMIC_ACQ_REL);
        } else if (rc != 0) {
            return (void *)1;
        }
        __atomic_fetch_add(&bar_rounds_done, 1, __ATOMIC_ACQ_REL);
    }
    return NULL;
}

static pthread_spinlock_t test_spin;
static int spin_counter;

static void *spin_worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 10; ++i) {
        if (pthread_spin_lock(&test_spin) != 0) return (void *)1;
        int cur = spin_counter;
        sched_yield();
        spin_counter = cur + 1;
        if (pthread_spin_unlock(&test_spin) != 0) return (void *)2;
    }
    return NULL;
}

static int check_rwlock_barrier_and_spin(void)
{
    pthread_t r1, r2, w, b1, b2, s1, s2;
    void *ret = NULL;

    rw_active_readers = rw_max_overlap = rw_writer_saw_zero = 0;
    if (pthread_create(&r1, NULL, rw_reader, NULL) != 0
        || pthread_create(&r2, NULL, rw_reader, NULL) != 0
        || pthread_create(&w, NULL, rw_writer, NULL) != 0
        || pthread_join(r1, &ret) != 0 || ret != NULL
        || pthread_join(r2, &ret) != 0 || ret != NULL
        || pthread_join(w, &ret) != 0 || ret != NULL
        || rw_max_overlap != 2 || !rw_writer_saw_zero) {
        PFAIL(50);
    }
    {
        struct timespec rt;
        if (clock_gettime(CLOCK_REALTIME, &rt) != 0
            || pthread_rwlock_rdlock(&test_rw) != 0
            || pthread_rwlock_timedwrlock(&test_rw, &rt) != ETIMEDOUT
            || pthread_rwlock_unlock(&test_rw) != 0) {
            PFAIL(54);
        }
    }

    bar_serial_count = bar_rounds_done = 0;
    if (pthread_barrier_init(&test_bar, NULL, 3) != 0
        || pthread_create(&b1, NULL, barrier_worker, NULL) != 0
        || pthread_create(&b2, NULL, barrier_worker, NULL) != 0) {
        PFAIL(51);
    }
    if (barrier_worker(NULL) != NULL
        || pthread_join(b1, &ret) != 0 || ret != NULL
        || pthread_join(b2, &ret) != 0 || ret != NULL
        || bar_serial_count != 3 || bar_rounds_done != 9
        || pthread_barrier_destroy(&test_bar) != 0) {
        PFAIL(52);
    }

    spin_counter = 0;
    if (pthread_spin_init(&test_spin, PTHREAD_PROCESS_PRIVATE) != 0
        || pthread_create(&s1, NULL, spin_worker, NULL) != 0
        || pthread_create(&s2, NULL, spin_worker, NULL) != 0
        || pthread_join(s1, &ret) != 0 || ret != NULL
        || pthread_join(s2, &ret) != 0 || ret != NULL
        || spin_counter != 20
        || pthread_spin_destroy(&test_spin) != 0) {
        PFAIL(53);
    }
    return 1;
}

/* ---- 5. Cancellation + LIFO cleanup inside pthread_cond_wait ---- */

static pthread_mutex_t cln_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cln_cv = PTHREAD_COND_INITIALIZER;
static int cln_order[4];
static int cln_len;
static volatile int cln_waiting;

static void cln_unlock_mtx(void *arg)
{
    cln_order[cln_len++] = 1;
    (void)pthread_mutex_unlock((pthread_mutex_t *)arg);
}

static void cln_record_two(void *arg)
{
    (void)arg;
    cln_order[cln_len++] = 2;
}

static void *cancel_worker(void *arg)
{
    int old = 0;

    (void)arg;
    (void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    (void)pthread_mutex_lock(&cln_mtx);
    pthread_cleanup_push(cln_unlock_mtx, &cln_mtx);
    pthread_cleanup_push(cln_record_two, NULL);
    cln_waiting = 1;
    /* Wait while cancel is disabled, then re-enable and block in cond_wait! */
    sched_yield();
    sched_yield();
    (void)pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    (void)pthread_cond_wait(&cln_cv, &cln_mtx);
    pthread_cleanup_pop(1);
    pthread_cleanup_pop(1);
    return NULL;
}

static pthread_once_t cancel_once = PTHREAD_ONCE_INIT;
static int cancel_once_recovered;

static void once_cancel_init(void)
{
    (void)pthread_cancel(pthread_self());
    pthread_testcancel();
}

static void once_recover_init(void)
{
    ++cancel_once_recovered;
}

static void *once_cancel_worker(void *arg)
{
    (void)arg;
    (void)pthread_once(&cancel_once, once_cancel_init);
    return NULL;
}

static int check_cancel_and_cleanup(void)
{
    pthread_t th;
    void *ret = NULL;

    cln_len = 0;
    cln_waiting = 0;
    if (pthread_create(&th, NULL, cancel_worker, NULL) != 0) PFAIL(60);
    while (!cln_waiting) {
        sched_yield();
    }
    if (pthread_cancel(th) != 0) PFAIL(61);
    if (pthread_join(th, &ret) != 0 || ret != PTHREAD_CANCELED) PFAIL(62);
    if (cln_len != 2 || cln_order[0] != 2 || cln_order[1] != 1) PFAIL(63);
    /* Mutex MUST be unlocked by cleanup handler after cond_wait re-acquired it! */
    if (pthread_mutex_trylock(&cln_mtx) != 0 || pthread_mutex_unlock(&cln_mtx) != 0) PFAIL(64);

    /* pthread_once cancellation rollback: next caller runs init_routine! */
    cancel_once_recovered = 0;
    if (pthread_create(&th, NULL, once_cancel_worker, NULL) != 0
        || pthread_join(th, &ret) != 0 || ret != PTHREAD_CANCELED
        || pthread_once(&cancel_once, once_recover_init) != 0
        || cancel_once_recovered != 1) {
        PFAIL(65);
    }
    return 1;
}

/* ---- 6. Thread-aware blocking pipe read/write & clock_nanosleep ---- */

struct pipe_arg {
    int fd;
    char out[16];
    ssize_t n;
};

static void *pipe_reader(void *arg)
{
    struct pipe_arg *pa = (struct pipe_arg *)arg;

    pa->n = read(pa->fd, pa->out, 8);
    return NULL;
}

static void *pipe_writer(void *arg)
{
    int fd = (int)(intptr_t)arg;
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 4000000L};

    (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &nap, NULL);
    if (write(fd, "PIPE_MT", 7) != 7) {
        return (void *)1;
    }
    return NULL;
}

static int sleep_order[2];
static int sleep_idx;

static void *sleeper_worker(void *arg)
{
    int ms = (int)(intptr_t)arg;
    struct timespec nap = {.tv_sec = 0, .tv_nsec = (long)ms * 1000000L};

    if (clock_nanosleep(CLOCK_MONOTONIC, 0, &nap, NULL) != 0) {
        return (void *)1;
    }
    int idx = __atomic_fetch_add(&sleep_idx, 1, __ATOMIC_ACQ_REL);
    if (idx >= 0 && idx < 2) {
        sleep_order[idx] = ms;
    }
    return NULL;
}

static sem_t mt_sem;

static void *sem_wait_worker(void *arg)
{
    (void)arg;
    return sem_wait(&mt_sem) == 0 ? NULL : (void *)1;
}

static void *sem_post_sleeper(void *arg)
{
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 4000000L};

    (void)arg;
    (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &nap, NULL);
    return sem_post(&mt_sem) == 0 ? NULL : (void *)1;
}

static int check_mt_io_and_sleep(void)
{
    int pfd[2];
    struct pipe_arg pa = {.fd = -1, .out = {0}, .n = -1};
    pthread_t tr, tw, ts1, ts2;
    void *ret = NULL;
    char ch = 0;

    if (pipe(pfd) != 0) PFAIL(70);
    pa.fd = pfd[0];
    if (pthread_create(&tr, NULL, pipe_reader, &pa) != 0
        || pthread_create(&tw, NULL, pipe_writer, (void *)(intptr_t)pfd[1]) != 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        PFAIL(71);
    }
    /* Wrong-direction read/write on pipe with >1 threads must return EBADF immediately, not hang! */
    errno = 0;
    if (read(pfd[1], &ch, 1) != -1 || errno != EBADF
        || (errno = 0, write(pfd[0], "x", 1) != -1 || errno != EBADF)) {
        (void)pthread_join(tr, NULL);
        (void)pthread_join(tw, NULL);
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        PFAIL(74);
    }
    if (pthread_join(tr, &ret) != 0
        || pthread_join(tw, &ret) != 0 || ret != NULL) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        PFAIL(71);
    }
    (void)close(pfd[0]);
    (void)close(pfd[1]);
    if (pa.n != 7 || memcmp(pa.out, "PIPE_MT", 7) != 0) PFAIL(72);

    sleep_idx = 0;
    if (pthread_create(&ts1, NULL, sleeper_worker, (void *)(intptr_t)35) != 0
        || pthread_create(&ts2, NULL, sleeper_worker, (void *)(intptr_t)5) != 0
        || pthread_join(ts1, &ret) != 0 || ret != NULL
        || pthread_join(ts2, &ret) != 0 || ret != NULL
        || sleep_idx != 2 || sleep_order[0] != 5 || sleep_order[1] != 35) {
        PFAIL(73);
    }

    /* sem_wait() waiting on a sibling thread inside clock_nanosleep() (all threads waiting). */
    if (sem_init(&mt_sem, 0, 0) != 0
        || pthread_create(&ts1, NULL, sem_wait_worker, NULL) != 0
        || pthread_create(&ts2, NULL, sem_post_sleeper, NULL) != 0
        || pthread_join(ts1, &ret) != 0 || ret != NULL
        || pthread_join(ts2, &ret) != 0 || ret != NULL
        || sem_destroy(&mt_sem) != 0) {
        PFAIL(75);
    }
    return 1;
}

/* ---- 7. Per-thread signals (pthread_sigmask / pthread_kill) & pthread_atfork ---- */

static volatile sig_atomic_t sig_hits;
static volatile pthread_t sig_last_tid;
static volatile int sig_worker_stage;

static void on_usr1(int signo)
{
    (void)signo;
    sig_last_tid = pthread_self();
    ++sig_hits;
}

static void *sig_masked_worker(void *arg)
{
    sigset_t set;
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 8000000L};

    (void)arg;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    if (pthread_sigmask(SIG_BLOCK, &set, NULL) != 0) return (void *)1;
    sig_worker_stage = 1;
    /* Main thread handles SIGUSR1 while we sleep with SIGUSR1 masked -> must NOT get spurious EINTR! */
    if (clock_nanosleep(CLOCK_MONOTONIC, 0, &nap, NULL) != 0) return (void *)5;
    while (sig_worker_stage == 1) {
        sched_yield();
    }
    /* Still masked: handler must NOT have run on this thread yet (only on main)! */
    if (sig_hits != 1) return (void *)2;
    if (pthread_sigmask(SIG_UNBLOCK, &set, NULL) != 0) return (void *)3;
    if (sig_hits != 2 || !pthread_equal(sig_last_tid, pthread_self())) return (void *)4;
    return NULL;
}

static int af_log[8];
static int af_len;
static volatile int af_stop;
static pthread_mutex_t af_priv_mtx = PTHREAD_MUTEX_INITIALIZER;
static int af_unlock_err;

static void af_prep1(void)
{
    af_log[af_len++] = 11;
    if (pthread_mutex_lock(&af_priv_mtx) != 0) af_unlock_err = 1;
}
static void af_par1(void)
{
    af_log[af_len++] = 21;
    if (pthread_mutex_unlock(&af_priv_mtx) != 0) af_unlock_err = 2;
}
static void af_chd1(void)
{
    af_log[af_len++] = 31;
    if (pthread_mutex_unlock(&af_priv_mtx) != 0) af_unlock_err = 3;
}
static void af_prep2(void) { af_log[af_len++] = 12; }
static void af_par2(void)  { af_log[af_len++] = 22; }
static void af_chd2(void)  { af_log[af_len++] = 32; }

static void *af_bg_worker(void *arg)
{
    (void)arg;
    while (!af_stop) {
        sched_yield();
    }
    return NULL;
}

static void *child_mini_worker(void *arg)
{
    return arg;
}

static int check_signals_and_atfork(void)
{
    struct sigaction sa;
    pthread_t st;
    pthread_t bg;
    void *ret = NULL;
    pid_t pid;
    int status = 0;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    sigemptyset(&sa.sa_mask);
    sig_hits = 0;
    sig_worker_stage = 0;
    if (sigaction(SIGUSR1, &sa, NULL) != 0
        || pthread_create(&st, NULL, sig_masked_worker, NULL) != 0) {
        PFAIL(80);
    }
    while (sig_worker_stage == 0) {
        sched_yield();
    }
    /* Deliver SIGUSR1 to self while masked worker sleeps (proves per-thread sig_epoch isolation!). */
    if (pthread_kill(pthread_self(), SIGUSR1) != 0 || sig_hits != 1) PFAIL(81);
    if (pthread_kill(st, 0) != 0 || pthread_kill(st, SIGUSR1) != 0) PFAIL(81);
    sig_worker_stage = 2;
    if (pthread_join(st, &ret) != 0 || ret != NULL) PFAIL(82);
    if (pthread_kill(st, 0) != ESRCH) PFAIL(83);

    af_len = 0;
    af_stop = 0;
    af_unlock_err = 0;
    if (pthread_atfork(af_prep1, af_par1, af_chd1) != 0
        || pthread_atfork(af_prep2, af_par2, af_chd2) != 0
        || pthread_create(&bg, NULL, af_bg_worker, NULL) != 0) {
        PFAIL(84);
    }
    sched_yield();
    pid = fork();
    if (pid < 0) {
        af_stop = 1;
        (void)pthread_join(bg, NULL);
        PFAIL(85);
    }
    if (pid == 0) {
        pthread_t ct;
        void *cret = NULL;

        if (af_unlock_err != 0 || af_len != 4 || af_log[0] != 12 || af_log[1] != 11
            || af_log[2] != 31 || af_log[3] != 32
            || pthread_mutex_lock(&af_priv_mtx) != 0
            || pthread_mutex_unlock(&af_priv_mtx) != 0) {
            _exit(91);
        }
        /* Child must be able to spawn and join a fresh thread after reset! */
        if (pthread_create(&ct, NULL, child_mini_worker, (void *)(intptr_t)99) != 0
            || pthread_join(ct, &cret) != 0 || cret != (void *)(intptr_t)99) {
            _exit(92);
        }
        _exit(0);
    }
    af_stop = 1;
    if (pthread_join(bg, NULL) != 0
        || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0
        || af_unlock_err != 0
        || af_len != 4 || af_log[0] != 12 || af_log[1] != 11
        || af_log[2] != 21 || af_log[3] != 22) {
        PFAIL(86);
    }
    return 1;
}

int main(void)
{
    if (!check_lifecycle_and_errno()
        || !check_once_and_tls()
        || !check_mutex_cond_and_pshared()
        || !check_rwlock_barrier_and_spin()
        || !check_cancel_and_cleanup()
        || !check_mt_io_and_sleep()
        || !check_signals_and_atfork()) {
        fprintf(stderr, "MICROS_PTHREAD_FAIL step=%d errno=%d\n", fail_step, errno);
        return 1;
    }
    puts("MICROS_PTHREAD_PROBE_PASS");
    return 0;
}
