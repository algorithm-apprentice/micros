#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_ipc_core.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct mq_descriptor {
    struct micros_posix_mq_shm *shm;
    size_t map_len;
    uint64_t owner_token;
    int access_mode;
    long flags;
    bool in_use;
    bool thread_notify_active;
    uint32_t thread_notify_gen;
    uint32_t thread_notify_seq;
    pthread_t thread_notify_watcher;
};

struct mq_cb_args {
    void (*fn)(union sigval);
    union sigval val;
};

struct mq_notify_watcher_ctx {
    struct mq_descriptor *desc;
    uint64_t owner_token;
    uint32_t my_gen;
    uint32_t expect_seq;
    void (*fn)(union sigval);
    union sigval val;
    bool has_attr;
    pthread_attr_t attr;
};

static struct mq_descriptor *mq_table;
static uint32_t mq_token_seq;

static void mq_atfork_child(void)
{
    if (mq_table == NULL) {
        return;
    }
    for (int i = 0; i < MQ_OPEN_MAX; ++i) {
        mq_table[i].thread_notify_active = false;
        ++mq_table[i].thread_notify_gen;
    }
}

static void *mq_notify_cb_trampoline(void *arg)
{
    struct mq_cb_args *cb = (struct mq_cb_args *)arg;
    void (*fn)(union sigval) = cb->fn;
    union sigval val = cb->val;

    free(cb);
    fn(val);
    return NULL;
}

static void mq_dispatch_cb(
    void (*fn)(union sigval),
    union sigval val,
    bool has_attr,
    const pthread_attr_t *notify_attr
)
{
    struct mq_cb_args *cb = (struct mq_cb_args *)malloc(sizeof(*cb));
    pthread_attr_t attr;
    pthread_t tid;

    if (has_attr && notify_attr != NULL) {
        attr = *notify_attr;
    } else {
        (void)pthread_attr_init(&attr);
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (cb != NULL) {
        cb->fn = fn;
        cb->val = val;
        if (pthread_create(&tid, &attr, mq_notify_cb_trampoline, cb) != 0) {
            free(cb);
            fn(val);
        }
    } else {
        fn(val);
    }
}

static void mq_watcher_cleanup(void *arg)
{
    struct mq_notify_watcher_ctx *ctx = (struct mq_notify_watcher_ctx *)arg;

    if (ctx->desc->thread_notify_gen == ctx->my_gen) {
        ctx->desc->thread_notify_active = false;
    }
    free(ctx);
}

static void *mq_notify_watcher_main(void *arg)
{
    struct mq_notify_watcher_ctx *ctx = (struct mq_notify_watcher_ctx *)arg;
    struct mq_descriptor *d = ctx->desc;

    pthread_cleanup_push(mq_watcher_cleanup, ctx);
    for (;;) {
        pthread_testcancel();
        if (!d->in_use || d->shm == NULL || d->owner_token != ctx->owner_token) {
            break;
        }
        uint32_t cur_seq = __atomic_load_n(&d->shm->notify_thread_seq, __ATOMIC_ACQUIRE);

        if (cur_seq != ctx->expect_seq) {
            if (d->thread_notify_gen == ctx->my_gen) {
                d->thread_notify_active = false;
            }
            mq_dispatch_cb(ctx->fn, ctx->val, ctx->has_attr, &ctx->attr);
            break;
        }
        if (!d->thread_notify_active || d->thread_notify_gen != ctx->my_gen) {
            break;
        }
        struct timespec req = {0, 1000000L};

        (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &req, NULL);
    }
    pthread_cleanup_pop(1);
    return NULL;
}

static void mq_stop_thread_notify(struct mq_descriptor *d)
{
    if (d->thread_notify_active) {
        d->thread_notify_active = false;
        ++d->thread_notify_gen;
        (void)pthread_cancel(d->thread_notify_watcher);
        (void)sched_yield();
    }
}

static struct mq_descriptor *mq_ensure_table(void)
{
    if (mq_table == NULL) {
        mq_table = (struct mq_descriptor *)calloc(MQ_OPEN_MAX, sizeof(*mq_table));
        if (mq_table != NULL) {
            micros_posix_mq_atfork_child_hook = mq_atfork_child;
        }
    }
    return mq_table;
}

static struct mq_descriptor *mq_lookup(mqd_t mqdes)
{
    if (mq_table == NULL || mqdes < 0 || mqdes >= MQ_OPEN_MAX || !mq_table[mqdes].in_use) {
        return NULL;
    }
    return &mq_table[mqdes];
}

static bool mq_abstime_is_valid(const struct timespec *ts)
{
    return ts != NULL && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

mqd_t mq_open(const char *name, int oflag, ...)
{
    char path[64];
    int rc;
    int acc = oflag & O_ACCMODE;
    mode_t mode = 0;
    long maxmsg = MICROS_POSIX_MQ_DEFAULT_MAXMSG;
    long msgsize = MICROS_POSIX_MQ_DEFAULT_MSGSIZE;
    size_t map_bytes = 0;
    int slot = -1;
    int fd = -1;
    bool created = false;
    struct stat st;
    void *mapped;
    struct micros_posix_mq_shm *shm;

    rc = micros_posix_ipc_format_path(name, "/.mq_", path, sizeof(path));
    if (rc != 0) {
        errno = rc;
        return (mqd_t)-1;
    }
    if ((oflag & ~(O_ACCMODE | O_CREAT | O_EXCL | O_NONBLOCK)) != 0
        || (acc != O_RDONLY && acc != O_WRONLY && acc != O_RDWR)) {
        errno = EINVAL;
        return (mqd_t)-1;
    }
    if (mq_ensure_table() == NULL) {
        errno = ENOMEM;
        return (mqd_t)-1;
    }
    for (int i = 0; i < MQ_OPEN_MAX; ++i) {
        if (!mq_table[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        errno = EMFILE;
        return (mqd_t)-1;
    }
    if ((oflag & O_CREAT) != 0) {
        va_list ap;
        const struct mq_attr *attr;

        va_start(ap, oflag);
        mode = (mode_t)va_arg(ap, unsigned int);
        attr = va_arg(ap, const struct mq_attr *);
        va_end(ap);
        if (attr != NULL) {
            if (attr->mq_maxmsg <= 0 || attr->mq_msgsize <= 0) {
                errno = EINVAL;
                return (mqd_t)-1;
            }
            maxmsg = attr->mq_maxmsg;
            msgsize = attr->mq_msgsize;
        }
    }
    if ((oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) {
        if (lstat(path, &st) == 0) {
            errno = EEXIST;
            return (mqd_t)-1;
        }
        if (!micros_posix_mq_compute_size(maxmsg, msgsize, &map_bytes, NULL)) {
            errno = EINVAL;
            return (mqd_t)-1;
        }
        fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode & (mode_t)0777);
        if (fd < 0) {
            return (mqd_t)-1;
        }
        created = true;
    } else if ((oflag & O_CREAT) != 0) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
            if (fd >= 0) {
                break;
            }
            if (errno != ENOENT) {
                return (mqd_t)-1;
            }
            if (!micros_posix_mq_compute_size(maxmsg, msgsize, &map_bytes, NULL)) {
                errno = EINVAL;
                return (mqd_t)-1;
            }
            fd = open(
                path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode & (mode_t)0777
            );
            if (fd >= 0) {
                created = true;
                break;
            }
            if (errno != EEXIST) {
                return (mqd_t)-1;
            }
        }
        if (fd < 0) {
            errno = EAGAIN;
            return (mqd_t)-1;
        }
    } else {
        fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
        if (fd < 0) {
            return (mqd_t)-1;
        }
    }
    int err = 0;

    if (!created) {
        if (fstat(fd, &st) != 0) {
            err = errno;
            goto fail;
        }
        if (!S_ISREG(st.st_mode)) {
            err = EINVAL;
            goto fail;
        }
        for (int tries = 0; st.st_size < 4096 && tries < 100; ++tries) {
            micros_posix_sleep_1ms();
            if (fstat(fd, &st) != 0) {
                err = errno;
                goto fail;
            }
        }
        if (st.st_size < 4096 || st.st_size > MICROS_POSIX_MQ_SHM_MAX_BYTES
            || (st.st_size % 4096) != 0) {
            err = EINVAL;
            goto fail;
        }
        map_bytes = (size_t)st.st_size;
    } else if (ftruncate(fd, (off_t)map_bytes) != 0) {
        err = errno;
        goto fail;
    }
    mapped = mmap(NULL, map_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        err = errno;
        goto fail;
    }
    (void)close(fd);
    fd = -1;
    shm = (struct micros_posix_mq_shm *)mapped;
    if (created) {
        (void)micros_posix_mq_init_shm(shm, maxmsg, msgsize);
    } else {
        size_t expected_bytes = 0;
        uint32_t expected_stride = 0;

        for (int tries = 0;
             __atomic_load_n(&shm->ready, __ATOMIC_ACQUIRE) == 0 && tries < 100; ++tries) {
            micros_posix_sleep_1ms();
        }
        if (__atomic_load_n(&shm->ready, __ATOMIC_ACQUIRE) == 0
            || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC
            || !micros_posix_mq_compute_size(
                (long)shm->maxmsg, (long)shm->msgsize, &expected_bytes, &expected_stride
            )
            || shm->map_bytes != map_bytes
            || expected_bytes != map_bytes
            || shm->slot_stride != expected_stride) {
            (void)munmap(mapped, map_bytes);
            errno = EINVAL;
            return (mqd_t)-1;
        }
    }
    {
        uint32_t next_gen = mq_table[slot].thread_notify_gen + 1U;

        mq_table[slot] = (struct mq_descriptor){
            .shm = shm,
            .map_len = map_bytes,
            .owner_token = ((uint64_t)(uint32_t)getpid() << 32) | (uint64_t)(++mq_token_seq),
            .access_mode = acc,
            .flags = (oflag & O_NONBLOCK) != 0 ? O_NONBLOCK : 0L,
            .in_use = true,
            .thread_notify_gen = next_gen,
        };
    }
    return (mqd_t)slot;

fail:
    if (fd >= 0) {
        (void)close(fd);
    }
    if (created) {
        (void)unlink(path);
    }
    errno = err;
    return (mqd_t)-1;
}

int mq_close(mqd_t mqdes)
{
    struct mq_descriptor *d = mq_lookup(mqdes);
    void *addr;
    size_t len;

    if (d == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    mq_stop_thread_notify(d);
    micros_posix_mq_clear_owner_notify(d->shm, (int64_t)getpid(), d->owner_token);
    addr = d->shm;
    len = d->map_len;
    d->in_use = false;
    d->shm = NULL;
    d->map_len = 0;
    return munmap(addr, len);
}

int mq_unlink(const char *name)
{
    char path[64];
    int rc = micros_posix_ipc_format_path(name, "/.mq_", path, sizeof(path));

    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return unlink(path);
}

int mq_getattr(mqd_t mqdes, struct mq_attr *mqstat)
{
    struct mq_descriptor *d = mq_lookup(mqdes);

    if (d == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    if (mqstat == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    mqstat->mq_flags = d->flags;
    mqstat->mq_maxmsg = (long)d->shm->maxmsg;
    mqstat->mq_msgsize = (long)d->shm->msgsize;
    mqstat->mq_curmsgs = (long)__atomic_load_n(&d->shm->curmsgs, __ATOMIC_ACQUIRE);
    return 0;
}

int mq_setattr(
    mqd_t mqdes,
    const struct mq_attr *restrict mqstat,
    struct mq_attr *restrict omqstat
)
{
    struct mq_descriptor *d = mq_lookup(mqdes);

    if (d == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    if (mqstat == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    long new_flags = (mqstat->mq_flags & O_NONBLOCK) != 0 ? O_NONBLOCK : 0L;

    if (omqstat != NULL) {
        (void)mq_getattr(mqdes, omqstat);
    }
    d->flags = new_flags;
    return 0;
}

static int mq_send_core(
    mqd_t mqdes,
    const char *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct mq_descriptor *d = mq_lookup(mqdes);
    sig_atomic_t epoch = micros_posix_signal_epoch;
    int64_t npid = 0;
    uint32_t nsig = 0;
    uint64_t nsival = 0;
    int rc;

    micros_posix_testcancel_if_active();
    if (d == NULL || (d->access_mode != O_WRONLY && d->access_mode != O_RDWR)) {
        return micros_posix_set_errno(EBADF);
    }
    rc = micros_posix_mq_try_send_ex(d->shm, msg_ptr, msg_len, msg_prio, &npid, &nsig, &nsival);
    if (rc == 0) {
        if (npid > 0 && nsig > 0) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_sigqueue(
                (uint64_t)npid, nsig, MICROS_SI_MESGQ, nsival, &pm_res
            );
        }
        return 0;
    }
    if (rc != MICROS_POSIX_EAGAIN) {
        return micros_posix_set_errno(rc);
    }
    if ((d->flags & O_NONBLOCK) != 0) {
        return micros_posix_set_errno(EAGAIN);
    }
    if (has_timeout && !mq_abstime_is_valid(abstime)) {
        return micros_posix_set_errno(EINVAL);
    }
    for (;;) {
        int werr = micros_posix_timed_wait_step(CLOCK_REALTIME, has_timeout, abstime, epoch);
        if (werr != 0) {
            return micros_posix_fail_wait(werr);
        }
        rc = micros_posix_mq_try_send_ex(d->shm, msg_ptr, msg_len, msg_prio, &npid, &nsig, &nsival);
        if (rc == 0) {
            if (npid > 0 && nsig > 0) {
                struct micros_application_pm_result pm_res = {0};

                (void)micros_application_sigqueue(
                    (uint64_t)npid, nsig, MICROS_SI_MESGQ, nsival, &pm_res
                );
            }
            return 0;
        }
        if (rc != MICROS_POSIX_EAGAIN) {
            return micros_posix_set_errno(rc);
        }
    }
}

int mq_send(mqd_t mqdes, const char *msg_ptr, size_t msg_len, unsigned int msg_prio)
{
    return mq_send_core(mqdes, msg_ptr, msg_len, msg_prio, false, NULL);
}

int mq_timedsend(
    mqd_t mqdes,
    const char *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    const struct timespec *abstime
)
{
    return mq_send_core(mqdes, msg_ptr, msg_len, msg_prio, true, abstime);
}

static ssize_t mq_receive_core(
    mqd_t mqdes,
    char *msg_ptr,
    size_t msg_len,
    unsigned int *msg_prio,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct mq_descriptor *d = mq_lookup(mqdes);
    sig_atomic_t epoch = micros_posix_signal_epoch;
    size_t got_len = 0;
    int rc;

    micros_posix_testcancel_if_active();
    if (d == NULL || (d->access_mode != O_RDONLY && d->access_mode != O_RDWR)) {
        return micros_posix_set_errno(EBADF);
    }
    rc = micros_posix_mq_try_receive(d->shm, msg_ptr, msg_len, msg_prio, &got_len);
    if (rc == 0) {
        return (ssize_t)got_len;
    }
    if (rc != MICROS_POSIX_EAGAIN) {
        return micros_posix_set_errno(rc);
    }
    if ((d->flags & O_NONBLOCK) != 0) {
        return micros_posix_set_errno(EAGAIN);
    }
    if (has_timeout && !mq_abstime_is_valid(abstime)) {
        return micros_posix_set_errno(EINVAL);
    }
    __atomic_fetch_add(&d->shm->recv_waiters, 1U, __ATOMIC_ACQ_REL);
    for (;;) {
        rc = micros_posix_mq_try_receive(d->shm, msg_ptr, msg_len, msg_prio, &got_len);
        if (rc == 0) {
            __atomic_fetch_sub(&d->shm->recv_waiters, 1U, __ATOMIC_ACQ_REL);
            return (ssize_t)got_len;
        }
        if (rc != MICROS_POSIX_EAGAIN) {
            __atomic_fetch_sub(&d->shm->recv_waiters, 1U, __ATOMIC_ACQ_REL);
            return micros_posix_set_errno(rc);
        }
        int werr = micros_posix_timed_wait_step(CLOCK_REALTIME, has_timeout, abstime, epoch);
        if (werr != 0) {
            __atomic_fetch_sub(&d->shm->recv_waiters, 1U, __ATOMIC_ACQ_REL);
            return micros_posix_fail_wait(werr);
        }
    }
}

ssize_t mq_receive(mqd_t mqdes, char *msg_ptr, size_t msg_len, unsigned int *msg_prio)
{
    return mq_receive_core(mqdes, msg_ptr, msg_len, msg_prio, false, NULL);
}

ssize_t mq_timedreceive(
    mqd_t mqdes,
    char *restrict msg_ptr,
    size_t msg_len,
    unsigned int *restrict msg_prio,
    const struct timespec *restrict abstime
)
{
    return mq_receive_core(mqdes, msg_ptr, msg_len, msg_prio, true, abstime);
}

int mq_notify(mqd_t mqdes, const struct sigevent *notification)
{
    struct mq_descriptor *d = mq_lookup(mqdes);
    pid_t my_pid;
    uint32_t mode = MICROS_POSIX_MQ_NOTIFY_NONE;
    uint32_t signo = 0;
    uint64_t sival64 = 0;
    int64_t existing_pid = 0;
    uint32_t seq_before = 0;
    int rc;

    if (d == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    my_pid = getpid();
    if (notification == NULL) {
        uint64_t cleared_token = 0;

        rc = micros_posix_mq_notify_set_ex(
            d->shm, (int64_t)my_pid, d->owner_token, false, 0, 0, 0,
            NULL, NULL, &cleared_token
        );
        mq_stop_thread_notify(d);
        if (cleared_token != 0 && mq_table != NULL) {
            for (int i = 0; i < MQ_OPEN_MAX; ++i) {
                if (mq_table[i].in_use && mq_table[i].owner_token == cleared_token) {
                    mq_stop_thread_notify(&mq_table[i]);
                }
            }
        }
        return rc == 0 ? 0 : micros_posix_set_errno(rc);
    }
    if (notification->sigev_notify == SIGEV_SIGNAL) {
        if (notification->sigev_signo < 1 || notification->sigev_signo >= NSIG) {
            return micros_posix_set_errno(EINVAL);
        }
        mode = MICROS_POSIX_MQ_NOTIFY_SIGNAL;
        signo = (uint32_t)notification->sigev_signo;
        sival64 = (uint64_t)(uintptr_t)notification->sigev_value.sival_ptr;
    } else if (notification->sigev_notify == SIGEV_THREAD) {
        if (notification->sigev_notify_function == NULL) {
            return micros_posix_set_errno(EINVAL);
        }
        mode = MICROS_POSIX_MQ_NOTIFY_THREAD;
        sival64 = (uint64_t)(uintptr_t)notification->sigev_value.sival_ptr;
    } else if (notification->sigev_notify == SIGEV_NONE) {
        mode = MICROS_POSIX_MQ_NOTIFY_NONE;
    } else {
        return micros_posix_set_errno(EINVAL);
    }
    rc = micros_posix_mq_notify_set_ex(
        d->shm, (int64_t)my_pid, d->owner_token, true, mode, signo, sival64,
        &existing_pid, &seq_before, NULL
    );
    if (rc == MICROS_POSIX_EBUSY && existing_pid > 0 && existing_pid != (int64_t)my_pid) {
        int saved = errno;
        if (kill((pid_t)existing_pid, 0) == -1 && errno == ESRCH) {
            micros_posix_mq_reclaim_stale_notify(d->shm, existing_pid);
            rc = micros_posix_mq_notify_set_ex(
                d->shm, (int64_t)my_pid, d->owner_token, true, mode, signo, sival64,
                &existing_pid, &seq_before, NULL
            );
        }
        errno = saved;
    }
    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    if (mode == MICROS_POSIX_MQ_NOTIFY_THREAD) {
        struct mq_notify_watcher_ctx *ctx =
            (struct mq_notify_watcher_ctx *)malloc(sizeof(*ctx));
        pthread_attr_t wattr;

        if (ctx == NULL) {
            micros_posix_mq_clear_owner_notify(d->shm, (int64_t)my_pid, d->owner_token);
            return micros_posix_set_errno(ENOMEM);
        }
        if (d->thread_notify_active && d->thread_notify_seq == seq_before) {
            mq_stop_thread_notify(d);
        }
        ++d->thread_notify_gen;
        d->thread_notify_seq = seq_before;
        d->thread_notify_active = true;
        ctx->desc = d;
        ctx->owner_token = d->owner_token;
        ctx->my_gen = d->thread_notify_gen;
        ctx->expect_seq = seq_before;
        ctx->fn = notification->sigev_notify_function;
        ctx->val = notification->sigev_value;
        if (notification->sigev_notify_attributes != NULL) {
            ctx->has_attr = true;
            ctx->attr = *notification->sigev_notify_attributes;
        } else {
            ctx->has_attr = false;
        }
        (void)pthread_attr_init(&wattr);
        (void)pthread_attr_setdetachstate(&wattr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&d->thread_notify_watcher, &wattr, mq_notify_watcher_main, ctx) != 0) {
            free(ctx);
            d->thread_notify_active = false;
            micros_posix_mq_clear_owner_notify(d->shm, (int64_t)my_pid, d->owner_token);
            return micros_posix_set_errno(EAGAIN);
        }
    }
    return 0;
}
