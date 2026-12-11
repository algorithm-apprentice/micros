#ifndef MICROS_LIB_POSIX_AIO_CORE_H
#define MICROS_LIB_POSIX_AIO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_POSIX_AIO_MAX = 32,
    MICROS_POSIX_AIO_LISTIO_MAX = 16,
    MICROS_AIO_NOTIFY_ATTR_BYTES = 32,
};

enum micros_aio_op {
    MICROS_AIO_OP_NONE = 0,
    MICROS_AIO_OP_READ = 1,
    MICROS_AIO_OP_WRITE = 2,
    MICROS_AIO_OP_FSYNC = 3,
    MICROS_AIO_OP_FDATASYNC = 4,
};

enum micros_aio_slot_state {
    MICROS_AIO_SLOT_FREE = 0,
    MICROS_AIO_SLOT_QUEUED = 1,
    MICROS_AIO_SLOT_IN_PROGRESS = 2,
};

enum micros_aio_cb_state {
    MICROS_AIO_CB_NONE = 0,
    MICROS_AIO_CB_IN_PROGRESS = 1,
    MICROS_AIO_CB_DONE = 2,
    MICROS_AIO_CB_CANCELED = 3,
    MICROS_AIO_CB_REAPED = 4,
};

enum micros_aio_notify_kind {
    MICROS_AIO_NOTIFY_NONE = 0,
    MICROS_AIO_NOTIFY_SIGNAL = 1,
    MICROS_AIO_NOTIFY_THREAD = 2,
};

enum micros_aio_cancel_status {
    MICROS_AIO_CANCEL_ALLDONE = 0,
    MICROS_AIO_CANCEL_CANCELED = 1,
    MICROS_AIO_CANCEL_NOTCANCELED = 2,
};

struct micros_aio_notify {
    int32_t kind;
    int32_t signo;
    uint64_t sival64;
    uint64_t sigmask;
    uintptr_t thread_fn;
    bool has_attr;
    uint8_t attr_bytes[MICROS_AIO_NOTIFY_ATTR_BYTES];
};

struct micros_aio_slot {
    uint8_t state;
    uint8_t op;
    int16_t batch_id;
    uint32_t seq;
    int32_t fd;
    int64_t offset;
    void *cb_ptr;
    void *buf;
    size_t nbytes;
    struct micros_aio_notify notify;
};

struct micros_aio_batch {
    bool in_use;
    bool wait_mode;
    bool has_notify;
    bool any_io_error;
    uint32_t remaining;
    struct micros_aio_notify notify;
};

struct micros_aio_queue {
    uint32_t next_seq;
    uint32_t queued_count;
    uint32_t active_count;
    struct micros_aio_slot slots[MICROS_POSIX_AIO_MAX];
    struct micros_aio_batch batches[MICROS_POSIX_AIO_LISTIO_MAX];
};

struct micros_aio_job {
    size_t slot_idx;
    uint32_t seq;
    uint8_t op;
    int32_t fd;
    int64_t offset;
    void *cb_ptr;
    void *buf;
    size_t nbytes;
};

struct micros_aio_cancel_list {
    size_t cb_count;
    void *canceled_cbs[MICROS_POSIX_AIO_MAX];
    size_t notify_count;
    struct micros_aio_notify notifies[MICROS_POSIX_AIO_MAX + MICROS_POSIX_AIO_LISTIO_MAX];
};

void micros_aio_queue_init(struct micros_aio_queue *q);
bool micros_aio_queue_validate(const struct micros_aio_queue *q);

int micros_aio_queue_batch_alloc(
    struct micros_aio_queue *q,
    bool wait_mode,
    bool has_notify,
    const struct micros_aio_notify *notify,
    int16_t *batch_id_out
);

void micros_aio_queue_batch_finish_submit(
    struct micros_aio_queue *q,
    int16_t batch_id,
    bool *should_notify_out,
    struct micros_aio_notify *notify_out
);

bool micros_aio_queue_batch_done(
    const struct micros_aio_queue *q,
    int16_t batch_id,
    bool *any_io_error_out
);

void micros_aio_queue_batch_release_or_orphan(
    struct micros_aio_queue *q,
    int16_t batch_id
);

int micros_aio_queue_enqueue(
    struct micros_aio_queue *q,
    void *cb_ptr,
    int32_t fd,
    uint8_t op,
    int64_t offset,
    void *buf,
    size_t nbytes,
    const struct micros_aio_notify *notify,
    int16_t batch_id,
    uint32_t *seq_out
);

bool micros_aio_queue_dequeue_next(
    struct micros_aio_queue *q,
    struct micros_aio_job *job_out
);

bool micros_aio_queue_complete(
    struct micros_aio_queue *q,
    size_t slot_idx,
    uint32_t seq,
    int io_err,
    void **cb_ptr_out,
    struct micros_aio_notify *req_notify_out,
    bool *has_batch_notify_out,
    struct micros_aio_notify *batch_notify_out
);

int micros_aio_queue_cancel(
    struct micros_aio_queue *q,
    int32_t fd,
    const void *cb_ptr,
    struct micros_aio_cancel_list *out_list
);

bool micros_aio_queue_is_active(const struct micros_aio_queue *q, const void *cb_ptr);

#endif
