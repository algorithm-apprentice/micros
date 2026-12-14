#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_ipc_core.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <semaphore.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

_Static_assert(
    sizeof(sem_t) == sizeof(struct micros_posix_sem_state),
    "public sem_t size must match internal semaphore state"
);

struct sem_named_entry {
    uint64_t ino;
    sem_t *mapped;
    uint32_t ref_count;
    bool in_use;
};

static struct sem_named_entry *sem_named_table;
static uint32_t sem_named_lock;

static void sem_table_lock(void)
{
    for (uint32_t spins = 0;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &sem_named_lock, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void sem_table_unlock(void)
{
    __atomic_store_n(&sem_named_lock, 0U, __ATOMIC_RELEASE);
}

static void sem_leave_wait_and_forward(struct micros_posix_sem_state *s)
{
    __atomic_fetch_sub(&s->waiters, 1U, __ATOMIC_ACQ_REL);
    if (
        __atomic_load_n(&s->value, __ATOMIC_SEQ_CST) > 0
        && __atomic_load_n(&s->waiters, __ATOMIC_SEQ_CST) > 0U
    ) {
        uint32_t flags = s->pshared ? MICROS_FUTEX_SHARED : MICROS_FUTEX_PRIVATE;

        (void)micros_posix_futex_wake_retry((const uint32_t *)&s->value, 1U, flags, NULL);
    }
}

static struct sem_named_entry *sem_ensure_table(void)
{
    if (sem_named_table == NULL) {
        sem_named_table = (struct sem_named_entry *)calloc(
            SEM_NSEMS_MAX, sizeof(*sem_named_table)
        );
    }
    return sem_named_table;
}

static struct micros_posix_sem_state *sem_state_ptr(sem_t *sem)
{
    return (struct micros_posix_sem_state *)(void *)sem;
}

static bool sem_abstime_is_valid(const struct timespec *ts)
{
    return ts != NULL && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

int sem_init(sem_t *sem, int pshared, unsigned int value)
{
    int rc = micros_posix_sem_init_state(sem_state_ptr(sem), pshared != 0, value);

    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

int sem_destroy(sem_t *sem)
{
    int rc = micros_posix_sem_destroy_state(sem_state_ptr(sem));

    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

int sem_trywait(sem_t *sem)
{
    int rc = micros_posix_sem_trywait_state(sem_state_ptr(sem));

    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

int sem_post(sem_t *sem)
{
    struct micros_posix_sem_state *s = sem_state_ptr(sem);
    int rc = micros_posix_sem_post_state(s);

    if (rc == 0 && __atomic_load_n(&s->waiters, __ATOMIC_SEQ_CST) > 0U) {
        uint32_t flags = s->pshared ? MICROS_FUTEX_SHARED : MICROS_FUTEX_PRIVATE;

        (void)micros_posix_futex_wake_retry((const uint32_t *)&s->value, 1U, flags, NULL);
    }
    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

int sem_getvalue(sem_t *restrict sem, int *restrict sval)
{
    int rc = micros_posix_sem_getvalue_state(sem_state_ptr(sem), sval);

    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

static int sem_wait_core(
    sem_t *sem, clockid_t clock_id, bool has_timeout, const struct timespec *abstime
)
{
    struct micros_posix_sem_state *s = sem_state_ptr(sem);
    sig_atomic_t epoch = micros_posix_signal_epoch;
    int rc;

    micros_posix_testcancel_if_active();
    rc = micros_posix_sem_trywait_state(s);

    if (rc == 0) {
        return 0;
    }
    if (rc != MICROS_POSIX_EAGAIN) {
        return micros_posix_set_errno(rc);
    }
    if (has_timeout) {
        if ((clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
            || !sem_abstime_is_valid(abstime)) {
            return micros_posix_set_errno(EINVAL);
        }
    }
    __atomic_fetch_add(&s->waiters, 1U, __ATOMIC_ACQ_REL);
    for (;;) {
        uint64_t timeout_ns = 0U;
        uint32_t flags;
        micros_runtime_result_t fres;

        if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->cancel_pending()) {
            sem_leave_wait_and_forward(s);
            micros_posix_testcancel_if_active();
        }
        if (
            micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->deliver_pending_signals != NULL
        ) {
            micros_posix_pthread_hooks->deliver_pending_signals();
        }
        rc = micros_posix_sem_trywait_state(s);
        if (rc == 0) {
            __atomic_fetch_sub(&s->waiters, 1U, __ATOMIC_ACQ_REL);
            return 0;
        }
        if (rc != MICROS_POSIX_EAGAIN) {
            sem_leave_wait_and_forward(s);
            return micros_posix_set_errno(rc);
        }
        if (micros_posix_signal_epoch != epoch) {
            sem_leave_wait_and_forward(s);
            return micros_posix_set_errno(EINTR);
        }
        if (has_timeout) {
            struct timespec now;

            if (clock_gettime(clock_id, &now) != 0) {
                int err = errno;

                sem_leave_wait_and_forward(s);
                return micros_posix_set_errno(err);
            }
            if (now.tv_sec > abstime->tv_sec
                || (now.tv_sec == abstime->tv_sec && now.tv_nsec >= abstime->tv_nsec)) {
                sem_leave_wait_and_forward(s);
                return micros_posix_set_errno(ETIMEDOUT);
            }
            uint64_t dsec = (uint64_t)abstime->tv_sec - (uint64_t)now.tv_sec;
            int64_t dnsec = abstime->tv_nsec - now.tv_nsec;

            if (dnsec < 0) {
                --dsec;
                dnsec += 1000000000L;
            }
            timeout_ns = dsec > (UINT64_MAX / UINT64_C(1000000000)) - 1U
                ? UINT64_MAX
                : dsec * UINT64_C(1000000000) + (uint64_t)dnsec;
            if (timeout_ns == 0U) {
                timeout_ns = 1U;
            }
        }
        flags = s->pshared ? MICROS_FUTEX_SHARED : MICROS_FUTEX_PRIVATE;
        fres = micros_runtime_futex_wait((const uint32_t *)&s->value, 0U, timeout_ns, flags);
        if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->cancel_pending()) {
            sem_leave_wait_and_forward(s);
            micros_posix_testcancel_if_active();
        }
        if (
            micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->deliver_pending_signals != NULL
        ) {
            micros_posix_pthread_hooks->deliver_pending_signals();
        }
        if (micros_posix_signal_epoch != epoch) {
            sem_leave_wait_and_forward(s);
            return micros_posix_set_errno(EINTR);
        }
        if (fres == MICROS_SYSCALL_ABI_TIMED_OUT && has_timeout) {
            struct timespec now;

            if (clock_gettime(clock_id, &now) == 0
                && (now.tv_sec > abstime->tv_sec
                    || (now.tv_sec == abstime->tv_sec && now.tv_nsec >= abstime->tv_nsec))) {
                sem_leave_wait_and_forward(s);
                return micros_posix_set_errno(ETIMEDOUT);
            }
        }
    }
}

int sem_wait(sem_t *sem)
{
    return sem_wait_core(sem, CLOCK_MONOTONIC, false, NULL);
}

int sem_timedwait(sem_t *restrict sem, const struct timespec *restrict abstime)
{
    return sem_wait_core(sem, CLOCK_REALTIME, true, abstime);
}

int sem_clockwait(
    sem_t *restrict sem,
    clockid_t clock_id,
    const struct timespec *restrict abstime
)
{
    return sem_wait_core(sem, clock_id, true, abstime);
}

static int sem_find_free_slot(void)
{
    struct sem_named_entry *tbl = sem_ensure_table();

    if (tbl == NULL) {
        return -1;
    }
    for (int i = 0; i < SEM_NSEMS_MAX; ++i) {
        if (!tbl[i].in_use) {
            return i;
        }
    }
    return -1;
}

sem_t *sem_open(const char *name, int oflag, ...)
{
    char path[64];
    int rc;
    mode_t mode = 0;
    unsigned int value = 0;
    int fd = -1;
    bool created = false;
    struct stat st;
    int slot;
    void *mapped;
    struct micros_posix_sem_state *s;

    rc = micros_posix_ipc_format_path(name, "/.sem_", path, sizeof(path));
    if (rc != 0) {
        errno = rc;
        return SEM_FAILED;
    }
    if ((oflag & ~(O_CREAT | O_EXCL)) != 0) {
        errno = EINVAL;
        return SEM_FAILED;
    }
    if ((oflag & O_CREAT) != 0) {
        va_list ap;

        va_start(ap, oflag);
        mode = (mode_t)va_arg(ap, unsigned int);
        value = va_arg(ap, unsigned int);
        va_end(ap);
        if (value > SEM_VALUE_MAX) {
            errno = EINVAL;
            return SEM_FAILED;
        }
    }
    if ((oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) {
        fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode & (mode_t)0777);
        if (fd < 0) {
            return SEM_FAILED;
        }
        created = true;
    } else if ((oflag & O_CREAT) != 0) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            fd = open(
                path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode & (mode_t)0777
            );
            if (fd >= 0) {
                created = true;
                break;
            }
            if (errno != EEXIST) {
                return SEM_FAILED;
            }
            fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
            if (fd >= 0) {
                break;
            }
            if (errno != ENOENT) {
                return SEM_FAILED;
            }
        }
        if (fd < 0) {
            errno = EAGAIN;
            return SEM_FAILED;
        }
    } else {
        fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
        if (fd < 0) {
            return SEM_FAILED;
        }
    }
    int err = 0;

    if (fstat(fd, &st) != 0) {
        err = errno;
        goto fail;
    }
    if (!created && !S_ISREG(st.st_mode)) {
        err = EINVAL;
        goto fail;
    }
    sem_table_lock();
    if (!created && sem_named_table != NULL) {
        /* POSIX idempotency: repeated sem_open on the same un-unlinked semaphore returns same pointer. */
        for (int i = 0; i < SEM_NSEMS_MAX; ++i) {
            if (sem_named_table[i].in_use && sem_named_table[i].ino == st.st_ino) {
                if (sem_named_table[i].ref_count == UINT32_MAX) {
                    sem_table_unlock();
                    err = EOVERFLOW;
                    goto fail;
                }
                ++sem_named_table[i].ref_count;
                sem_t *existing = sem_named_table[i].mapped;
                sem_table_unlock();
                (void)close(fd);
                return existing;
            }
        }
    }
    if (sem_ensure_table() == NULL) {
        sem_table_unlock();
        err = ENOMEM;
        goto fail;
    }
    slot = sem_find_free_slot();
    if (slot < 0) {
        sem_table_unlock();
        err = EMFILE;
        goto fail;
    }
    sem_named_table[slot].in_use = true;
    sem_named_table[slot].ino = 0;
    sem_named_table[slot].mapped = NULL;
    sem_named_table[slot].ref_count = 0;
    sem_table_unlock();
    if (created) {
        if (ftruncate(fd, 4096) != 0) {
            err = errno;
            goto fail_slot;
        }
    } else {
        for (int tries = 0; st.st_size < 4096 && tries < 100; ++tries) {
            micros_posix_sleep_1ms();
            if (fstat(fd, &st) != 0) {
                err = errno;
                goto fail_slot;
            }
        }
        if (st.st_size < 4096) {
            err = EINVAL;
            goto fail_slot;
        }
    }
    mapped = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        err = errno;
        goto fail_slot;
    }
    (void)close(fd);
    fd = -1;
    s = (struct micros_posix_sem_state *)mapped;
    if (created) {
        (void)micros_posix_sem_init_state(s, true, value);
    } else {
        for (int tries = 0;
             __atomic_load_n(&s->ready, __ATOMIC_ACQUIRE) == 0 && tries < 100; ++tries) {
            micros_posix_sleep_1ms();
        }
        if (__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE) == 0
            || __atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_SEM_MAGIC) {
            (void)munmap(mapped, 4096);
            sem_table_lock();
            sem_named_table[slot].in_use = false;
            sem_table_unlock();
            errno = EINVAL;
            return SEM_FAILED;
        }
    }
    sem_table_lock();
    sem_named_table[slot] = (struct sem_named_entry){
        .ino = st.st_ino,
        .mapped = (sem_t *)mapped,
        .ref_count = 1,
        .in_use = true,
    };
    sem_table_unlock();
    return (sem_t *)mapped;

fail_slot:
    sem_table_lock();
    sem_named_table[slot].in_use = false;
    sem_table_unlock();
fail:
    if (fd >= 0) {
        (void)close(fd);
    }
    if (created) {
        (void)unlink(path);
    }
    errno = err;
    return SEM_FAILED;
}

int sem_close(sem_t *sem)
{
    void *unmap_addr = NULL;

    if (sem == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    sem_table_lock();
    if (sem_named_table == NULL) {
        sem_table_unlock();
        return micros_posix_set_errno(EINVAL);
    }
    for (int i = 0; i < SEM_NSEMS_MAX; ++i) {
        if (sem_named_table[i].in_use && sem_named_table[i].mapped == sem) {
            --sem_named_table[i].ref_count;
            if (sem_named_table[i].ref_count == 0) {
                unmap_addr = sem_named_table[i].mapped;
                sem_named_table[i].in_use = false;
                sem_named_table[i].mapped = NULL;
                sem_named_table[i].ino = 0;
            }
            sem_table_unlock();
            if (unmap_addr != NULL) {
                return munmap(unmap_addr, 4096);
            }
            return 0;
        }
    }
    sem_table_unlock();
    return micros_posix_set_errno(EINVAL);
}

int sem_unlink(const char *name)
{
    char path[64];
    int rc = micros_posix_ipc_format_path(name, "/.sem_", path, sizeof(path));

    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return unlink(path);
}
