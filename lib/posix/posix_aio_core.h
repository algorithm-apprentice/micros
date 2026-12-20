#ifndef PLIBC_LIB_POSIX_AIO_CORE_H
#define PLIBC_LIB_POSIX_AIO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_AIO_MAX = 32,
    PLIBC_AIO_LISTIO_MAX = 16,
    PLIBC_AIO_NOTIFY_ATTR_BYTES = 32,
};

enum plibc_aio_op {
    PLIBC_AIO_OP_NONE = 0,
    PLIBC_AIO_OP_READ = 1,
    PLIBC_AIO_OP_WRITE = 2,
    PLIBC_AIO_OP_FSYNC = 3,
    PLIBC_AIO_OP_FDATASYNC = 4,
};

enum plibc_aio_slot_state {
    PLIBC_AIO_SLOT_FREE = 0,
    PLIBC_AIO_SLOT_QUEUED = 1,
    PLIBC_AIO_SLOT_IN_PROGRESS = 2,
};

enum plibc_aio_cb_state {
    PLIBC_AIO_CB_NONE = 0,
    PLIBC_AIO_CB_IN_PROGRESS = 1,
    PLIBC_AIO_CB_DONE = 2,
    PLIBC_AIO_CB_CANCELED = 3,
    PLIBC_AIO_CB_REAPED = 4,
};

enum plibc_aio_notify_kind {
    PLIBC_AIO_NOTIFY_NONE = 0,
    PLIBC_AIO_NOTIFY_SIGNAL = 1,
    PLIBC_AIO_NOTIFY_THREAD = 2,
};

enum plibc_aio_cancel_status {
    PLIBC_AIO_CANCEL_ALLDONE = 0,
    PLIBC_AIO_CANCEL_CANCELED = 1,
    PLIBC_AIO_CANCEL_NOTCANCELED = 2,
};

struct plibc_aio_notify {
    int32_t kind;
    int32_t signo;
    uint64_t sival64;
    uint64_t sigmask;
    uintptr_t thread_fn;
    bool has_attr;
    uint8_t attr_bytes[PLIBC_AIO_NOTIFY_ATTR_BYTES];
};

struct plibc_aio_slot {
    uint8_t state;
    uint8_t op;
    int16_t batch_id;
    uint32_t seq;
    int32_t fd;
    int64_t offset;
    void *cb_ptr;
    void *buf;
    size_t nbytes;
    struct plibc_aio_notify notify;
};

struct plibc_aio_batch {
    bool in_use;
    bool wait_mode;
    bool has_notify;
    bool any_io_error;
    uint32_t remaining;
    struct plibc_aio_notify notify;
};

struct plibc_aio_queue {
    uint32_t next_seq;
    uint32_t queued_count;
    uint32_t active_count;
    struct plibc_aio_slot slots[PLIBC_AIO_MAX];
    struct plibc_aio_batch batches[PLIBC_AIO_LISTIO_MAX];
};

struct plibc_aio_job {
    size_t slot_idx;
    uint32_t seq;
    uint8_t op;
    int32_t fd;
    int64_t offset;
    void *cb_ptr;
    void *buf;
    size_t nbytes;
};

struct plibc_aio_cancel_list {
    size_t cb_count;
    void *canceled_cbs[PLIBC_AIO_MAX];
    size_t notify_count;
    struct plibc_aio_notify notifies[PLIBC_AIO_MAX + PLIBC_AIO_LISTIO_MAX];
};

void plibc_aio_queue_init(struct plibc_aio_queue *q);
bool plibc_aio_queue_validate(const struct plibc_aio_queue *q);

int plibc_aio_queue_batch_alloc(
    struct plibc_aio_queue *q,
    bool wait_mode,
    bool has_notify,
    const struct plibc_aio_notify *notify,
    int16_t *batch_id_out
);

void plibc_aio_queue_batch_finish_submit(
    struct plibc_aio_queue *q,
    int16_t batch_id,
    bool *should_notify_out,
    struct plibc_aio_notify *notify_out
);

bool plibc_aio_queue_batch_done(
    const struct plibc_aio_queue *q,
    int16_t batch_id,
    bool *any_io_error_out
);

void plibc_aio_queue_batch_release_or_orphan(
    struct plibc_aio_queue *q,
    int16_t batch_id
);

int plibc_aio_queue_enqueue(
    struct plibc_aio_queue *q,
    void *cb_ptr,
    int32_t fd,
    uint8_t op,
    int64_t offset,
    void *buf,
    size_t nbytes,
    const struct plibc_aio_notify *notify,
    int16_t batch_id,
    uint32_t *seq_out
);

bool plibc_aio_queue_dequeue_next(
    struct plibc_aio_queue *q,
    struct plibc_aio_job *job_out
);

bool plibc_aio_queue_complete(
    struct plibc_aio_queue *q,
    size_t slot_idx,
    uint32_t seq,
    int io_err,
    void **cb_ptr_out,
    struct plibc_aio_notify *req_notify_out,
    bool *has_batch_notify_out,
    struct plibc_aio_notify *batch_notify_out
);

int plibc_aio_queue_cancel(
    struct plibc_aio_queue *q,
    int32_t fd,
    const void *cb_ptr,
    struct plibc_aio_cancel_list *out_list
);

bool plibc_aio_queue_is_active(const struct plibc_aio_queue *q, const void *cb_ptr);

#endif
