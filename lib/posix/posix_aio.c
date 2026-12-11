#include "lib/posix/posix_aio_core.h"
#include "lib/posix/posix_internal.h"

#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

_Static_assert(
    sizeof(pthread_attr_t) <= MICROS_AIO_NOTIFY_ATTR_BYTES,
    "pthread_attr_t must fit inside micros_aio_notify.attr_bytes"
);
_Static_assert(AIO_MAX == MICROS_POSIX_AIO_MAX, "AIO_MAX mismatch");
_Static_assert(AIO_LISTIO_MAX == MICROS_POSIX_AIO_LISTIO_MAX, "AIO_LISTIO_MAX mismatch");
_Static_assert(AIO_ALLDONE == MICROS_AIO_CANCEL_ALLDONE, "AIO_ALLDONE mismatch");
_Static_assert(AIO_CANCELED == MICROS_AIO_CANCEL_CANCELED, "AIO_CANCELED mismatch");
_Static_assert(AIO_NOTCANCELED == MICROS_AIO_CANCEL_NOTCANCELED, "AIO_NOTCANCELED mismatch");

enum {
    AIO_WORKERS_MAX = 2,
    AIO_WORKER_IDLE_NS = 25000000L,
    AIO_SUSPEND_SLICE_NS = 5000000L,
};

struct aio_cb_thread_args {
    void (*fn)(union sigval);
    union sigval val;
    sigset_t sigmask;
};

static pthread_mutex_t aio_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t aio_work_cond;
static pthread_cond_t aio_done_cond;
static struct micros_aio_queue *aio_queue;
static bool aio_initialized;
static uint32_t aio_worker_count;
static uint32_t aio_idle_workers;

static void aio_atfork_child(void)
{
    /* Async-signal-safe reset in forked child: parent worker threads do not exist here. */
    aio_mutex = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    aio_initialized = false;
    aio_worker_count = 0;
    aio_idle_workers = 0;
    if (aio_queue != NULL) {
        micros_aio_queue_init(aio_queue);
    }
}

static bool aio_ensure_init_locked(void)
{
    if (aio_initialized) {
        return true;
    }
    if (aio_queue == NULL) {
        aio_queue = (struct micros_aio_queue *)malloc(sizeof(*aio_queue));
        if (aio_queue == NULL) {
            return false;
        }
    }
    micros_aio_queue_init(aio_queue);
    pthread_condattr_t cattr;

    if (pthread_condattr_init(&cattr) != 0) {
        return false;
    }
    (void)pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    if (pthread_cond_init(&aio_work_cond, &cattr) != 0) {
        (void)pthread_condattr_destroy(&cattr);
        return false;
    }
    if (pthread_cond_init(&aio_done_cond, &cattr) != 0) {
        (void)pthread_cond_destroy(&aio_work_cond);
        (void)pthread_condattr_destroy(&cattr);
        return false;
    }
    (void)pthread_condattr_destroy(&cattr);
    micros_posix_aio_atfork_child_hook = aio_atfork_child;
    aio_initialized = true;
    return true;
}

static void aio_mutex_unlock_cleanup(void *arg)
{
    (void)pthread_mutex_unlock((pthread_mutex_t *)arg);
}

struct lio_wait_cleanup_ctx {
    int16_t batch_id;
    bool released;
};

static void lio_wait_cleanup(void *arg)
{
    struct lio_wait_cleanup_ctx *c = (struct lio_wait_cleanup_ctx *)arg;

    if (!c->released && aio_queue != NULL) {
        micros_aio_queue_batch_release_or_orphan(aio_queue, c->batch_id);
        c->released = true;
    }
    (void)pthread_mutex_unlock(&aio_mutex);
}

static struct timespec aio_mono_add(struct timespec base, int64_t add_sec, long add_nsec)
{
    struct timespec out;
    int64_t sec = base.tv_sec;
    int64_t nsec = (int64_t)base.tv_nsec + (int64_t)add_nsec;

    if (nsec >= 1000000000L) {
        if (sec < INT64_MAX) {
            ++sec;
            nsec -= 1000000000L;
        } else {
            out.tv_sec = INT64_MAX;
            out.tv_nsec = 999999999L;
            return out;
        }
    }
    if (add_sec > INT64_MAX - sec) {
        out.tv_sec = INT64_MAX;
        out.tv_nsec = 999999999L;
    } else {
        out.tv_sec = sec + add_sec;
        out.tv_nsec = (long)nsec;
    }
    return out;
}

static bool aio_ts_ge(struct timespec a, struct timespec b)
{
    return a.tv_sec > b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec >= b.tv_nsec);
}

static bool aio_encode_sigevent(
    const struct sigevent *sev,
    struct micros_aio_notify *out
)
{
    memset(out, 0, sizeof(*out));
    if (sev == NULL || sev->sigev_notify == SIGEV_NONE) {
        out->kind = MICROS_AIO_NOTIFY_NONE;
        return true;
    }
    if (sev->sigev_notify == SIGEV_SIGNAL) {
        if (sev->sigev_signo < 1 || sev->sigev_signo >= NSIG) {
            return false;
        }
        out->kind = MICROS_AIO_NOTIFY_SIGNAL;
        out->signo = sev->sigev_signo;
        out->sival64 = (uint64_t)(uintptr_t)sev->sigev_value.sival_ptr;
        return true;
    }
    if (sev->sigev_notify == SIGEV_THREAD) {
        sigset_t cur_mask = 0;

        if (sev->sigev_notify_function == NULL) {
            return false;
        }
        (void)pthread_sigmask(SIG_SETMASK, NULL, &cur_mask);
        out->kind = MICROS_AIO_NOTIFY_THREAD;
        out->sival64 = (uint64_t)(uintptr_t)sev->sigev_value.sival_ptr;
        out->sigmask = (uint64_t)cur_mask;
        out->thread_fn = (uintptr_t)sev->sigev_notify_function;
        if (sev->sigev_notify_attributes != NULL) {
            out->has_attr = true;
            memcpy(out->attr_bytes, sev->sigev_notify_attributes, sizeof(pthread_attr_t));
        }
        return true;
    }
    return false;
}

static void *aio_cb_thread_trampoline(void *arg)
{
    struct aio_cb_thread_args *a = (struct aio_cb_thread_args *)arg;
    void (*fn)(union sigval) = a->fn;
    union sigval val = a->val;
    sigset_t sigmask = a->sigmask;

    free(a);
    (void)pthread_sigmask(SIG_SETMASK, &sigmask, NULL);
    fn(val);
    return NULL;
}

static void aio_deliver_notify(const struct micros_aio_notify *n)
{
    if (n == NULL || n->kind == MICROS_AIO_NOTIFY_NONE) {
        return;
    }
    if (n->kind == MICROS_AIO_NOTIFY_SIGNAL) {
        struct micros_application_pm_result res = {0};

        (void)micros_application_sigqueue(
            (uint64_t)getpid(), (uint32_t)n->signo, MICROS_SI_ASYNCIO, n->sival64, &res
        );
        return;
    }
    if (n->kind == MICROS_AIO_NOTIFY_THREAD) {
        void (*fn)(union sigval) = (void (*)(union sigval))n->thread_fn;
        union sigval val = {0};
        sigset_t cb_mask = (sigset_t)n->sigmask;
        struct aio_cb_thread_args *a = (struct aio_cb_thread_args *)malloc(sizeof(*a));
        pthread_attr_t attr;
        pthread_t tid;

        val.sival_ptr = (void *)(uintptr_t)n->sival64;
        if (n->has_attr) {
            memcpy(&attr, n->attr_bytes, sizeof(attr));
        } else {
            (void)pthread_attr_init(&attr);
        }
        (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (a != NULL) {
            a->fn = fn;
            a->val = val;
            a->sigmask = cb_mask;
            if (pthread_create(&tid, &attr, aio_cb_thread_trampoline, a) == 0) {
                return;
            }
            free(a);
        }
        {
            sigset_t saved_mask = 0;
            int mask_rc = pthread_sigmask(SIG_SETMASK, &cb_mask, &saved_mask);

            fn(val);
            if (mask_rc == 0) {
                (void)pthread_sigmask(SIG_SETMASK, &saved_mask, NULL);
            }
        }
    }
}

static ssize_t aio_execute_job(const struct micros_aio_job *job, int *err_out)
{
    *err_out = 0;
    if (job->op == MICROS_AIO_OP_FSYNC || job->op == MICROS_AIO_OP_FDATASYNC) {
        int rc = job->op == MICROS_AIO_OP_FDATASYNC ? fdatasync(job->fd) : fsync(job->fd);

        if (rc != 0) {
            *err_out = errno;
            return -1;
        }
        return 0;
    }
    if (job->nbytes == 0) {
        return 0;
    }
    struct stat st;
    bool is_reg = (fstat(job->fd, &st) == 0 && S_ISREG(st.st_mode));

    if (job->op == MICROS_AIO_OP_READ) {
        if (is_reg) {
            size_t done = 0;

            while (done < job->nbytes) {
                if (job->offset < 0 || (uint64_t)done > (uint64_t)INT64_MAX - (uint64_t)job->offset) {
                    if (done > 0) {
                        return (ssize_t)done;
                    }
                    *err_out = job->offset < 0 ? EINVAL : EOVERFLOW;
                    return -1;
                }
                ssize_t n = pread(
                    job->fd, (uint8_t *)job->buf + done, job->nbytes - done,
                    job->offset + (off_t)done
                );

                if (n > 0) {
                    done += (size_t)n;
                } else if (n == 0) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    if (done > 0) {
                        return (ssize_t)done;
                    }
                    *err_out = errno;
                    return -1;
                }
            }
            return (ssize_t)done;
        }
        for (;;) {
            ssize_t n = read(job->fd, job->buf, job->nbytes);

            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0) {
                *err_out = errno;
                return -1;
            }
            return n;
        }
    }
    if (job->op == MICROS_AIO_OP_WRITE) {
        int fl = fcntl(job->fd, F_GETFL);

        if (fl < 0) {
            *err_out = errno;
            return -1;
        }
        if (is_reg && (fl & O_APPEND) == 0) {
            size_t done = 0;

            while (done < job->nbytes) {
                if (job->offset < 0 || (uint64_t)done > (uint64_t)INT64_MAX - (uint64_t)job->offset) {
                    if (done > 0) {
                        return (ssize_t)done;
                    }
                    *err_out = job->offset < 0 ? EINVAL : EOVERFLOW;
                    return -1;
                }
                ssize_t n = pwrite(
                    job->fd, (const uint8_t *)job->buf + done, job->nbytes - done,
                    job->offset + (off_t)done
                );

                if (n > 0) {
                    done += (size_t)n;
                } else if (n == 0) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    if (done > 0) {
                        return (ssize_t)done;
                    }
                    *err_out = errno;
                    return -1;
                }
            }
            return (ssize_t)done;
        }
        if (is_reg) {
            /* O_APPEND on regular file: ignore aio_offset and write full request. */
            size_t done = 0;

            while (done < job->nbytes) {
                ssize_t n = write(job->fd, (const uint8_t *)job->buf + done, job->nbytes - done);

                if (n > 0) {
                    done += (size_t)n;
                } else if (n == 0) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    if (done > 0) {
                        return (ssize_t)done;
                    }
                    *err_out = errno;
                    return -1;
                }
            }
            return (ssize_t)done;
        }
        for (;;) {
            ssize_t n = write(job->fd, job->buf, job->nbytes);

            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0) {
                *err_out = errno;
                return -1;
            }
            return n;
        }
    }
    *err_out = EINVAL;
    return -1;
}

static void *aio_worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        struct micros_aio_job job;
        bool got_job = false;

        (void)pthread_mutex_lock(&aio_mutex);
        for (;;) {
            if (aio_queue != NULL && micros_aio_queue_dequeue_next(aio_queue, &job)) {
                got_job = true;
                break;
            }
            struct timespec now = {0, 0};

            (void)clock_gettime(CLOCK_MONOTONIC, &now);
            struct timespec dl = aio_mono_add(now, 0, AIO_WORKER_IDLE_NS);

            ++aio_idle_workers;
            int wrc = pthread_cond_timedwait(&aio_work_cond, &aio_mutex, &dl);
            --aio_idle_workers;
            if (aio_queue != NULL && micros_aio_queue_dequeue_next(aio_queue, &job)) {
                got_job = true;
                break;
            }
            if (wrc == ETIMEDOUT) {
                break;
            }
        }
        if (!got_job) {
            if (aio_worker_count > 0) {
                --aio_worker_count;
            }
            (void)pthread_mutex_unlock(&aio_mutex);
            return NULL;
        }
        (void)pthread_mutex_unlock(&aio_mutex);

        int io_err = 0;
        ssize_t io_ret = aio_execute_job(&job, &io_err);
        void *cb_ptr = NULL;
        struct micros_aio_notify req_n;
        bool has_batch_n = false;
        struct micros_aio_notify batch_n;
        bool completed = false;

        (void)pthread_mutex_lock(&aio_mutex);
        if (aio_queue != NULL) {
            completed = micros_aio_queue_complete(
                aio_queue, job.slot_idx, job.seq, io_err,
                &cb_ptr, &req_n, &has_batch_n, &batch_n
            );
            if (completed && cb_ptr != NULL) {
                struct aiocb *cb = (struct aiocb *)cb_ptr;

                __atomic_store_n(&cb->__aio_error, io_err, __ATOMIC_RELAXED);
                __atomic_store_n(&cb->__aio_return, io_ret, __ATOMIC_RELAXED);
                __atomic_store_n(&cb->__aio_state, MICROS_AIO_CB_DONE, __ATOMIC_RELEASE);
                (void)pthread_cond_broadcast(&aio_done_cond);
            }
        }
        (void)pthread_mutex_unlock(&aio_mutex);

        if (completed) {
            aio_deliver_notify(&req_n);
            if (has_batch_n) {
                aio_deliver_notify(&batch_n);
            }
        }
    }
}

static bool aio_ensure_worker_started(void)
{
    bool need_spawn = false;

    (void)pthread_mutex_lock(&aio_mutex);
    if (aio_queue != NULL && aio_queue->queued_count > 0) {
        if (aio_idle_workers > 0) {
            (void)pthread_cond_signal(&aio_work_cond);
        }
        if (
            aio_queue->queued_count > aio_idle_workers
            && aio_worker_count < AIO_WORKERS_MAX
        ) {
            ++aio_worker_count;
            need_spawn = true;
        }
    }
    (void)pthread_mutex_unlock(&aio_mutex);
    if (!need_spawn) {
        return true;
    }
    pthread_attr_t attr;
    pthread_t tid;
    sigset_t all_sigs;
    sigset_t saved_sigs = 0;
    int mask_rc;
    int create_rc;

    (void)pthread_attr_init(&attr);
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    (void)sigfillset(&all_sigs);
    mask_rc = pthread_sigmask(SIG_SETMASK, &all_sigs, &saved_sigs);
    create_rc = pthread_create(&tid, &attr, aio_worker_main, NULL);
    if (mask_rc == 0) {
        (void)pthread_sigmask(SIG_SETMASK, &saved_sigs, NULL);
    }
    if (create_rc != 0) {
        bool has_other = false;

        (void)pthread_mutex_lock(&aio_mutex);
        if (aio_worker_count > 0) {
            --aio_worker_count;
        }
        has_other = (aio_worker_count > 0);
        (void)pthread_mutex_unlock(&aio_mutex);
        return has_other;
    }
    return true;
}

static int aio_validate_submit(
    const struct aiocb *aiocbp,
    uint8_t op,
    struct micros_aio_notify *notify_out
)
{
    int fl;
    int acc;

    if (aiocbp == NULL) {
        return EINVAL;
    }
    if (!aio_encode_sigevent(&aiocbp->aio_sigevent, notify_out)) {
        return EINVAL;
    }
    fl = fcntl(aiocbp->aio_fildes, F_GETFL);
    if (fl < 0) {
        return EBADF;
    }
    acc = fl & O_ACCMODE;
    if (op == MICROS_AIO_OP_READ && acc != O_RDONLY && acc != O_RDWR) {
        return EBADF;
    }
    if (
        (op == MICROS_AIO_OP_WRITE || op == MICROS_AIO_OP_FSYNC || op == MICROS_AIO_OP_FDATASYNC)
        && acc != O_WRONLY && acc != O_RDWR
    ) {
        return EBADF;
    }
    if (op != MICROS_AIO_OP_FSYNC && op != MICROS_AIO_OP_FDATASYNC) {
        if (aiocbp->aio_reqprio < 0 || aiocbp->aio_reqprio > AIO_PRIO_DELTA_MAX) {
            return EINVAL;
        }
        if (aiocbp->aio_nbytes > (size_t)SSIZE_MAX) {
            return EINVAL;
        }
        if (aiocbp->aio_nbytes > 0 && aiocbp->aio_buf == NULL) {
            return EFAULT;
        }
        if (aiocbp->aio_offset < 0) {
            struct stat st;

            if (
                fstat(aiocbp->aio_fildes, &st) == 0
                && S_ISREG(st.st_mode)
                && !(op == MICROS_AIO_OP_WRITE && (fl & O_APPEND) != 0)
            ) {
                return EINVAL;
            }
        }
    }
    return 0;
}

static int aio_submit_single(struct aiocb *aiocbp, uint8_t op)
{
    struct micros_aio_notify notify;
    int err = aio_validate_submit(aiocbp, op, &notify);
    uint32_t seq = 0;

    if (err != 0) {
        return micros_posix_set_errno(err);
    }
    (void)pthread_mutex_lock(&aio_mutex);
    if (!aio_ensure_init_locked()) {
        (void)pthread_mutex_unlock(&aio_mutex);
        return micros_posix_set_errno(EAGAIN);
    }
    err = micros_aio_queue_enqueue(
        aio_queue, aiocbp, aiocbp->aio_fildes, op, aiocbp->aio_offset,
        (void *)(uintptr_t)aiocbp->aio_buf, aiocbp->aio_nbytes, &notify, -1, &seq
    );
    if (err == 0) {
        __atomic_store_n(&aiocbp->__aio_error, EINPROGRESS, __ATOMIC_RELAXED);
        __atomic_store_n(&aiocbp->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
        aiocbp->__aio_seq = seq;
        __atomic_store_n(&aiocbp->__aio_state, MICROS_AIO_CB_IN_PROGRESS, __ATOMIC_RELEASE);
    }
    (void)pthread_mutex_unlock(&aio_mutex);
    if (err != 0) {
        return micros_posix_set_errno(err);
    }
    if (!aio_ensure_worker_started()) {
        /* Roll back only if the request is still queued and was not already picked up. */
        int cst = AIO_ALLDONE;

        (void)pthread_mutex_lock(&aio_mutex);
        if (aio_queue != NULL) {
            cst = micros_aio_queue_cancel(aio_queue, aiocbp->aio_fildes, aiocbp, NULL);
            if (cst == MICROS_AIO_CANCEL_CANCELED) {
                __atomic_store_n(&aiocbp->__aio_error, 0, __ATOMIC_RELAXED);
                __atomic_store_n(&aiocbp->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
                __atomic_store_n(&aiocbp->__aio_state, MICROS_AIO_CB_NONE, __ATOMIC_RELEASE);
            }
        }
        (void)pthread_mutex_unlock(&aio_mutex);
        if (cst == MICROS_AIO_CANCEL_CANCELED) {
            return micros_posix_set_errno(EAGAIN);
        }
    }
    return 0;
}

int aio_read(struct aiocb *aiocbp)
{
    return aio_submit_single(aiocbp, MICROS_AIO_OP_READ);
}

int aio_write(struct aiocb *aiocbp)
{
    return aio_submit_single(aiocbp, MICROS_AIO_OP_WRITE);
}

int aio_fsync(int op, struct aiocb *aiocbp)
{
    if (op == O_SYNC) {
        return aio_submit_single(aiocbp, MICROS_AIO_OP_FSYNC);
    }
    if (op == O_DSYNC) {
        return aio_submit_single(aiocbp, MICROS_AIO_OP_FDATASYNC);
    }
    return micros_posix_set_errno(EINVAL);
}

int aio_error(const struct aiocb *aiocbp)
{
    int state;

    if (aiocbp == NULL) {
        return EINVAL;
    }
    state = __atomic_load_n(&aiocbp->__aio_state, __ATOMIC_ACQUIRE);
    if (state == MICROS_AIO_CB_IN_PROGRESS) {
        return EINPROGRESS;
    }
    if (state == MICROS_AIO_CB_DONE || state == MICROS_AIO_CB_CANCELED) {
        return __atomic_load_n(&aiocbp->__aio_error, __ATOMIC_RELAXED);
    }
    return EINVAL;
}

ssize_t aio_return(struct aiocb *aiocbp)
{
    int state;
    int err;
    ssize_t ret;

    if (aiocbp == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    state = __atomic_load_n(&aiocbp->__aio_state, __ATOMIC_ACQUIRE);
    if (state != MICROS_AIO_CB_DONE && state != MICROS_AIO_CB_CANCELED) {
        return micros_posix_set_errno(EINVAL);
    }
    err = __atomic_load_n(&aiocbp->__aio_error, __ATOMIC_RELAXED);
    ret = __atomic_load_n(&aiocbp->__aio_return, __ATOMIC_RELAXED);
    if (
        !__atomic_compare_exchange_n(
            &aiocbp->__aio_state, &state, MICROS_AIO_CB_REAPED,
            false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED
        )
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    if (ret == -1 && err != 0) {
        errno = err;
    }
    return ret;
}

int aio_cancel(int fildes, struct aiocb *aiocbp)
{
    if (fcntl(fildes, F_GETFL) < 0) {
        return micros_posix_set_errno(EBADF);
    }
    if (aiocbp != NULL && aiocbp->aio_fildes != fildes) {
        return micros_posix_set_errno(EINVAL);
    }
    struct micros_aio_cancel_list *clist =
        (struct micros_aio_cancel_list *)malloc(sizeof(*clist));

    if (clist == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    int status = AIO_ALLDONE;

    (void)pthread_mutex_lock(&aio_mutex);
    if (aio_queue != NULL) {
        status = micros_aio_queue_cancel(aio_queue, fildes, aiocbp, clist);
        for (size_t i = 0; i < clist->cb_count; ++i) {
            struct aiocb *cb = (struct aiocb *)clist->canceled_cbs[i];

            if (cb != NULL) {
                __atomic_store_n(&cb->__aio_error, ECANCELED, __ATOMIC_RELAXED);
                __atomic_store_n(&cb->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
                __atomic_store_n(&cb->__aio_state, MICROS_AIO_CB_CANCELED, __ATOMIC_RELEASE);
            }
        }
        if (clist->cb_count > 0) {
            (void)pthread_cond_broadcast(&aio_done_cond);
        }
    } else {
        memset(clist, 0, sizeof(*clist));
    }
    (void)pthread_mutex_unlock(&aio_mutex);

    for (size_t i = 0; i < clist->notify_count; ++i) {
        aio_deliver_notify(&clist->notifies[i]);
    }
    free(clist);
    return status;
}

int aio_suspend(
    const struct aiocb *const list[],
    int nent,
    const struct timespec *timeout
)
{
    bool has_any = false;
    sig_atomic_t entry_epoch = micros_posix_signal_epoch;
    struct timespec deadline = {0, 0};

    pthread_testcancel();
    if (nent < 0 || (nent > 0 && list == NULL)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (timeout != NULL) {
        if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L) {
            return micros_posix_set_errno(EINVAL);
        }
    }
    /* Lock-free fast path (async-signal-safe when any entry is already completed). */
    for (int i = 0; i < nent; ++i) {
        if (list[i] != NULL) {
            has_any = true;
            if (__atomic_load_n(&list[i]->__aio_state, __ATOMIC_ACQUIRE)
                != MICROS_AIO_CB_IN_PROGRESS) {
                return 0;
            }
        }
    }
    if (!has_any) {
        return 0;
    }
    if (timeout != NULL) {
        struct timespec now = {0, 0};

        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        deadline = aio_mono_add(now, timeout->tv_sec, timeout->tv_nsec);
    }

    int rc = 0;

    (void)pthread_mutex_lock(&aio_mutex);
    pthread_cleanup_push(aio_mutex_unlock_cleanup, &aio_mutex);
    if (!aio_ensure_init_locked()) {
        rc = EAGAIN;
    } else {
        for (;;) {
            bool any_done = false;

            for (int i = 0; i < nent; ++i) {
                if (
                    list[i] != NULL
                    && __atomic_load_n(&list[i]->__aio_state, __ATOMIC_ACQUIRE)
                        != MICROS_AIO_CB_IN_PROGRESS
                ) {
                    any_done = true;
                    break;
                }
            }
            if (any_done) {
                rc = 0;
                break;
            }
            if (micros_posix_signal_epoch != entry_epoch) {
                rc = EINTR;
                break;
            }
            struct timespec now = {0, 0};

            (void)clock_gettime(CLOCK_MONOTONIC, &now);
            if (timeout != NULL && aio_ts_ge(now, deadline)) {
                rc = EAGAIN;
                break;
            }
            struct timespec step_dl = aio_mono_add(now, 0, AIO_SUSPEND_SLICE_NS);

            if (timeout != NULL && aio_ts_ge(step_dl, deadline)) {
                step_dl = deadline;
            }
            (void)pthread_cond_timedwait(&aio_done_cond, &aio_mutex, &step_dl);
        }
    }
    pthread_cleanup_pop(1);
    return rc == 0 ? 0 : micros_posix_set_errno(rc);
}

int lio_listio(
    int mode,
    struct aiocb *restrict const list[restrict],
    int nent,
    struct sigevent *restrict sig
)
{
    struct micros_aio_notify batch_notify;
    int16_t batch_id = -1;
    bool any_submit_failed = false;
    bool hit_eagain = false;
    bool immediate_notify = false;
    struct micros_aio_notify imm_notify_val;
    int submitted = 0;
    sig_atomic_t entry_epoch = micros_posix_signal_epoch;

    if (
        (mode != LIO_WAIT && mode != LIO_NOWAIT)
        || nent < 0
        || nent > AIO_LISTIO_MAX
        || (nent > 0 && list == NULL)
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    if (mode == LIO_NOWAIT) {
        if (!aio_encode_sigevent(sig, &batch_notify)) {
            return micros_posix_set_errno(EINVAL);
        }
    } else {
        memset(&batch_notify, 0, sizeof(batch_notify));
    }

    int item_errs[AIO_LISTIO_MAX];
    uint8_t item_ops[AIO_LISTIO_MAX];
    bool item_submitted[AIO_LISTIO_MAX];

    for (int i = 0; i < nent; ++i) {
        struct micros_aio_notify tmp_notify;

        item_errs[i] = 0;
        item_ops[i] = MICROS_AIO_OP_NONE;
        item_submitted[i] = false;
        if (list[i] == NULL || list[i]->aio_lio_opcode == LIO_NOP) {
            continue;
        }
        if (list[i]->aio_lio_opcode == LIO_READ) {
            item_ops[i] = MICROS_AIO_OP_READ;
        } else if (list[i]->aio_lio_opcode == LIO_WRITE) {
            item_ops[i] = MICROS_AIO_OP_WRITE;
        } else {
            item_errs[i] = EINVAL;
            continue;
        }
        item_errs[i] = aio_validate_submit(list[i], item_ops[i], &tmp_notify);
    }

    (void)pthread_mutex_lock(&aio_mutex);
    if (!aio_ensure_init_locked()) {
        (void)pthread_mutex_unlock(&aio_mutex);
        return micros_posix_set_errno(EAGAIN);
    }
    if (
        micros_aio_queue_batch_alloc(
            aio_queue, mode == LIO_WAIT, mode == LIO_NOWAIT && sig != NULL,
            &batch_notify, &batch_id
        ) != 0
    ) {
        (void)pthread_mutex_unlock(&aio_mutex);
        return micros_posix_set_errno(EAGAIN);
    }

    for (int i = 0; i < nent; ++i) {
        if (list[i] == NULL || list[i]->aio_lio_opcode == LIO_NOP) {
            continue;
        }
        if (item_errs[i] != 0) {
            if (!micros_aio_queue_is_active(aio_queue, list[i])) {
                __atomic_store_n(&list[i]->__aio_error, item_errs[i], __ATOMIC_RELAXED);
                __atomic_store_n(&list[i]->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
                __atomic_store_n(&list[i]->__aio_state, MICROS_AIO_CB_DONE, __ATOMIC_RELEASE);
            }
            any_submit_failed = true;
            continue;
        }
        struct micros_aio_notify item_notify;

        (void)aio_encode_sigevent(&list[i]->aio_sigevent, &item_notify);
        uint32_t seq = 0;
        int qerr = micros_aio_queue_enqueue(
            aio_queue, list[i], list[i]->aio_fildes, item_ops[i], list[i]->aio_offset,
            (void *)(uintptr_t)list[i]->aio_buf, list[i]->aio_nbytes,
            &item_notify, batch_id, &seq
        );

        if (qerr != 0) {
            if (!micros_aio_queue_is_active(aio_queue, list[i])) {
                __atomic_store_n(&list[i]->__aio_error, qerr, __ATOMIC_RELAXED);
                __atomic_store_n(&list[i]->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
                __atomic_store_n(&list[i]->__aio_state, MICROS_AIO_CB_DONE, __ATOMIC_RELEASE);
            }
            any_submit_failed = true;
            if (qerr == EAGAIN) {
                hit_eagain = true;
            }
            continue;
        }
        __atomic_store_n(&list[i]->__aio_error, EINPROGRESS, __ATOMIC_RELAXED);
        __atomic_store_n(&list[i]->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
        list[i]->__aio_seq = seq;
        __atomic_store_n(&list[i]->__aio_state, MICROS_AIO_CB_IN_PROGRESS, __ATOMIC_RELEASE);
        item_submitted[i] = true;
        ++submitted;
    }
    micros_aio_queue_batch_finish_submit(aio_queue, batch_id, &immediate_notify, &imm_notify_val);
    (void)pthread_mutex_unlock(&aio_mutex);

    if (submitted > 0) {
        int want_workers = submitted < AIO_WORKERS_MAX ? submitted : AIO_WORKERS_MAX;
        bool worker_ok = false;

        for (int w = 0; w < want_workers; ++w) {
            if (aio_ensure_worker_started()) {
                worker_ok = true;
            }
        }
        if (!worker_ok) {
            /* Roll back only entries still queued; leave any already picked up intact. */
            bool any_rolled_back = false;

            (void)pthread_mutex_lock(&aio_mutex);
            if (aio_queue != NULL) {
                for (int i = 0; i < nent; ++i) {
                    if (
                        item_submitted[i]
                        && micros_aio_queue_cancel(
                            aio_queue, list[i]->aio_fildes, list[i], NULL
                        ) == MICROS_AIO_CANCEL_CANCELED
                    ) {
                        __atomic_store_n(&list[i]->__aio_error, EAGAIN, __ATOMIC_RELAXED);
                        __atomic_store_n(&list[i]->__aio_return, (ssize_t)-1, __ATOMIC_RELAXED);
                        __atomic_store_n(
                            &list[i]->__aio_state, MICROS_AIO_CB_DONE, __ATOMIC_RELEASE
                        );
                        any_rolled_back = true;
                    }
                }
                if (any_rolled_back && mode == LIO_WAIT) {
                    micros_aio_queue_batch_release_or_orphan(aio_queue, batch_id);
                }
            }
            (void)pthread_mutex_unlock(&aio_mutex);
            if (any_rolled_back) {
                return micros_posix_set_errno(EAGAIN);
            }
        }
    }

    if (mode == LIO_NOWAIT) {
        if (immediate_notify && !any_submit_failed) {
            aio_deliver_notify(&imm_notify_val);
        }
        if (any_submit_failed) {
            return micros_posix_set_errno(hit_eagain ? EAGAIN : EIO);
        }
        return 0;
    }

    /* LIO_WAIT: block until all submitted operations finish or a signal interrupts. */
    int wait_err = 0;
    bool any_io_err = false;
    struct lio_wait_cleanup_ctx wctx = {.batch_id = batch_id, .released = false};

    (void)pthread_mutex_lock(&aio_mutex);
    pthread_cleanup_push(lio_wait_cleanup, &wctx);
    for (;;) {
        if (micros_aio_queue_batch_done(aio_queue, batch_id, &any_io_err)) {
            break;
        }
        if (micros_posix_signal_epoch != entry_epoch) {
            wait_err = EINTR;
            break;
        }
        struct timespec now = {0, 0};

        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        struct timespec step_dl = aio_mono_add(now, 0, AIO_SUSPEND_SLICE_NS);

        (void)pthread_cond_timedwait(&aio_done_cond, &aio_mutex, &step_dl);
    }
    micros_aio_queue_batch_release_or_orphan(aio_queue, batch_id);
    wctx.released = true;
    pthread_cleanup_pop(1);

    if (wait_err != 0) {
        return micros_posix_set_errno(wait_err);
    }
    if (any_submit_failed || any_io_err) {
        return micros_posix_set_errno(hit_eagain ? EAGAIN : EIO);
    }
    return 0;
}
