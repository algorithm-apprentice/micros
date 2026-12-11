#include "lib/posix/posix_aio_core.h"
#include "lib/posix/posix_core.h"

#include <string.h>

static bool aio_bytes_are_zero(const void *ptr, size_t len)
{
    const uint8_t *b = (const uint8_t *)ptr;

    for (size_t i = 0; i < len; ++i) {
        if (b[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool aio_op_is_valid(uint8_t op)
{
    return op == MICROS_AIO_OP_READ
        || op == MICROS_AIO_OP_WRITE
        || op == MICROS_AIO_OP_FSYNC
        || op == MICROS_AIO_OP_FDATASYNC;
}

void micros_aio_queue_init(struct micros_aio_queue *q)
{
    if (q == NULL) {
        return;
    }
    memset(q, 0, sizeof(*q));
    q->next_seq = 1U;
}

bool micros_aio_queue_validate(const struct micros_aio_queue *q)
{
    uint32_t queued = 0;
    uint32_t active = 0;
    uint32_t batch_refs[MICROS_POSIX_AIO_LISTIO_MAX];

    if (q == NULL || q->next_seq == 0) {
        return false;
    }
    memset(batch_refs, 0, sizeof(batch_refs));
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        const struct micros_aio_slot *s = &q->slots[i];

        if (s->state == MICROS_AIO_SLOT_FREE) {
            if (!aio_bytes_are_zero(s, sizeof(*s))) {
                return false;
            }
            continue;
        }
        if (
            (s->state != MICROS_AIO_SLOT_QUEUED && s->state != MICROS_AIO_SLOT_IN_PROGRESS)
            || !aio_op_is_valid(s->op)
            || s->cb_ptr == NULL
            || s->seq == 0
            || s->seq >= q->next_seq
            || s->batch_id < -1
            || s->batch_id >= MICROS_POSIX_AIO_LISTIO_MAX
        ) {
            return false;
        }
        if (s->batch_id >= 0) {
            if (!q->batches[s->batch_id].in_use) {
                return false;
            }
            ++batch_refs[s->batch_id];
        }
        for (size_t j = 0; j < i; ++j) {
            if (q->slots[j].state != MICROS_AIO_SLOT_FREE && q->slots[j].cb_ptr == s->cb_ptr) {
                return false;
            }
        }
        ++active;
        if (s->state == MICROS_AIO_SLOT_QUEUED) {
            ++queued;
        }
    }
    if (queued != q->queued_count || active != q->active_count) {
        return false;
    }
    for (size_t b = 0; b < MICROS_POSIX_AIO_LISTIO_MAX; ++b) {
        const struct micros_aio_batch *batch = &q->batches[b];

        if (!batch->in_use) {
            if (!aio_bytes_are_zero(batch, sizeof(*batch))) {
                return false;
            }
            continue;
        }
        if (batch->remaining != batch_refs[b]) {
            return false;
        }
    }
    return true;
}

int micros_aio_queue_batch_alloc(
    struct micros_aio_queue *q,
    bool wait_mode,
    bool has_notify,
    const struct micros_aio_notify *notify,
    int16_t *batch_id_out
)
{
    if (q == NULL || batch_id_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    *batch_id_out = -1;
    for (int16_t i = 0; i < MICROS_POSIX_AIO_LISTIO_MAX; ++i) {
        if (!q->batches[i].in_use) {
            memset(&q->batches[i], 0, sizeof(q->batches[i]));
            q->batches[i].in_use = true;
            q->batches[i].wait_mode = wait_mode;
            q->batches[i].has_notify = !wait_mode && has_notify && notify != NULL;
            if (q->batches[i].has_notify) {
                q->batches[i].notify = *notify;
            }
            *batch_id_out = i;
            return 0;
        }
    }
    return MICROS_POSIX_EAGAIN;
}

void micros_aio_queue_batch_finish_submit(
    struct micros_aio_queue *q,
    int16_t batch_id,
    bool *should_notify_out,
    struct micros_aio_notify *notify_out
)
{
    if (should_notify_out != NULL) {
        *should_notify_out = false;
    }
    if (
        q == NULL
        || batch_id < 0
        || batch_id >= MICROS_POSIX_AIO_LISTIO_MAX
        || !q->batches[batch_id].in_use
    ) {
        return;
    }
    struct micros_aio_batch *b = &q->batches[batch_id];

    if (!b->wait_mode && b->remaining == 0) {
        if (b->has_notify && should_notify_out != NULL && notify_out != NULL) {
            *should_notify_out = true;
            *notify_out = b->notify;
        }
        memset(b, 0, sizeof(*b));
    }
}

bool micros_aio_queue_batch_done(
    const struct micros_aio_queue *q,
    int16_t batch_id,
    bool *any_io_error_out
)
{
    if (
        q == NULL
        || batch_id < 0
        || batch_id >= MICROS_POSIX_AIO_LISTIO_MAX
        || !q->batches[batch_id].in_use
    ) {
        if (any_io_error_out != NULL) {
            *any_io_error_out = false;
        }
        return true;
    }
    const struct micros_aio_batch *b = &q->batches[batch_id];

    if (any_io_error_out != NULL) {
        *any_io_error_out = b->any_io_error;
    }
    return b->remaining == 0;
}

void micros_aio_queue_batch_release_or_orphan(
    struct micros_aio_queue *q,
    int16_t batch_id
)
{
    if (
        q == NULL
        || batch_id < 0
        || batch_id >= MICROS_POSIX_AIO_LISTIO_MAX
        || !q->batches[batch_id].in_use
    ) {
        return;
    }
    struct micros_aio_batch *b = &q->batches[batch_id];

    if (b->remaining == 0) {
        memset(b, 0, sizeof(*b));
    } else {
        b->wait_mode = false;
        b->has_notify = false;
        memset(&b->notify, 0, sizeof(b->notify));
    }
}

bool micros_aio_queue_is_active(const struct micros_aio_queue *q, const void *cb_ptr)
{
    if (q == NULL || cb_ptr == NULL) {
        return false;
    }
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        if (q->slots[i].state != MICROS_AIO_SLOT_FREE && q->slots[i].cb_ptr == cb_ptr) {
            return true;
        }
    }
    return false;
}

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
)
{
    size_t free_idx = MICROS_POSIX_AIO_MAX;

    if (
        q == NULL
        || cb_ptr == NULL
        || !aio_op_is_valid(op)
        || batch_id < -1
        || batch_id >= MICROS_POSIX_AIO_LISTIO_MAX
        || (batch_id >= 0 && !q->batches[batch_id].in_use)
    ) {
        return MICROS_POSIX_EINVAL;
    }
    if (q->next_seq == UINT32_MAX) {
        return MICROS_POSIX_EAGAIN;
    }
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        if (q->slots[i].state == MICROS_AIO_SLOT_FREE) {
            if (free_idx == MICROS_POSIX_AIO_MAX) {
                free_idx = i;
            }
        } else if (q->slots[i].cb_ptr == cb_ptr) {
            return MICROS_POSIX_EINVAL;
        }
    }
    if (free_idx == MICROS_POSIX_AIO_MAX) {
        return MICROS_POSIX_EAGAIN;
    }
    uint32_t seq = q->next_seq++;
    struct micros_aio_slot *s = &q->slots[free_idx];

    memset(s, 0, sizeof(*s));
    s->state = MICROS_AIO_SLOT_QUEUED;
    s->op = op;
    s->batch_id = batch_id;
    s->seq = seq;
    s->fd = fd;
    s->offset = offset;
    s->cb_ptr = cb_ptr;
    s->buf = buf;
    s->nbytes = nbytes;
    if (notify != NULL) {
        s->notify = *notify;
    }
    ++q->queued_count;
    ++q->active_count;
    if (batch_id >= 0) {
        ++q->batches[batch_id].remaining;
    }
    if (seq_out != NULL) {
        *seq_out = seq;
    }
    return 0;
}

bool micros_aio_queue_dequeue_next(
    struct micros_aio_queue *q,
    struct micros_aio_job *job_out
)
{
    size_t best_idx = MICROS_POSIX_AIO_MAX;
    uint32_t best_seq = UINT32_MAX;

    if (q == NULL || job_out == NULL || q->queued_count == 0) {
        return false;
    }
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        if (q->slots[i].state == MICROS_AIO_SLOT_QUEUED && q->slots[i].seq < best_seq) {
            best_seq = q->slots[i].seq;
            best_idx = i;
        }
    }
    if (best_idx == MICROS_POSIX_AIO_MAX) {
        return false;
    }
    struct micros_aio_slot *s = &q->slots[best_idx];

    s->state = MICROS_AIO_SLOT_IN_PROGRESS;
    --q->queued_count;
    *job_out = (struct micros_aio_job){
        .slot_idx = best_idx,
        .seq = s->seq,
        .op = s->op,
        .fd = s->fd,
        .offset = s->offset,
        .cb_ptr = s->cb_ptr,
        .buf = s->buf,
        .nbytes = s->nbytes,
    };
    return true;
}

static void aio_batch_account_finish(
    struct micros_aio_queue *q,
    int16_t batch_id,
    bool had_error,
    bool *has_batch_notify_out,
    struct micros_aio_notify *batch_notify_out
)
{
    if (has_batch_notify_out != NULL) {
        *has_batch_notify_out = false;
    }
    if (batch_id < 0 || batch_id >= MICROS_POSIX_AIO_LISTIO_MAX || !q->batches[batch_id].in_use) {
        return;
    }
    struct micros_aio_batch *b = &q->batches[batch_id];

    if (had_error) {
        b->any_io_error = true;
    }
    if (b->remaining > 0) {
        --b->remaining;
    }
    if (b->remaining == 0 && !b->wait_mode) {
        if (b->has_notify && has_batch_notify_out != NULL && batch_notify_out != NULL) {
            *has_batch_notify_out = true;
            *batch_notify_out = b->notify;
        }
        memset(b, 0, sizeof(*b));
    }
}

bool micros_aio_queue_complete(
    struct micros_aio_queue *q,
    size_t slot_idx,
    uint32_t seq,
    int io_err,
    void **cb_ptr_out,
    struct micros_aio_notify *req_notify_out,
    bool *has_batch_notify_out,
    struct micros_aio_notify *batch_notify_out
)
{
    if (has_batch_notify_out != NULL) {
        *has_batch_notify_out = false;
    }
    if (cb_ptr_out != NULL) {
        *cb_ptr_out = NULL;
    }
    if (req_notify_out != NULL) {
        memset(req_notify_out, 0, sizeof(*req_notify_out));
    }
    if (q == NULL || slot_idx >= MICROS_POSIX_AIO_MAX) {
        return false;
    }
    struct micros_aio_slot *s = &q->slots[slot_idx];

    if (s->state != MICROS_AIO_SLOT_IN_PROGRESS || s->seq != seq) {
        return false;
    }
    int16_t batch_id = s->batch_id;

    if (cb_ptr_out != NULL) {
        *cb_ptr_out = s->cb_ptr;
    }
    if (req_notify_out != NULL) {
        *req_notify_out = s->notify;
    }
    memset(s, 0, sizeof(*s));
    if (q->active_count > 0) {
        --q->active_count;
    }
    aio_batch_account_finish(q, batch_id, io_err != 0, has_batch_notify_out, batch_notify_out);
    return true;
}

int micros_aio_queue_cancel(
    struct micros_aio_queue *q,
    int32_t fd,
    const void *cb_ptr,
    struct micros_aio_cancel_list *out_list
)
{
    bool saw_in_progress = false;
    size_t canceled = 0;

    if (out_list != NULL) {
        memset(out_list, 0, sizeof(*out_list));
    }
    if (q == NULL) {
        return MICROS_AIO_CANCEL_ALLDONE;
    }
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        struct micros_aio_slot *s = &q->slots[i];

        if (s->state == MICROS_AIO_SLOT_FREE) {
            continue;
        }
        if (cb_ptr != NULL) {
            if (s->cb_ptr != cb_ptr || s->fd != fd) {
                continue;
            }
        } else if (s->fd != fd) {
            continue;
        }
        if (s->state == MICROS_AIO_SLOT_IN_PROGRESS) {
            saw_in_progress = true;
            continue;
        }
        int16_t batch_id = s->batch_id;
        void *canceled_cb = s->cb_ptr;
        struct micros_aio_notify req_n = s->notify;
        bool has_batch_n = false;
        struct micros_aio_notify batch_n;

        memset(s, 0, sizeof(*s));
        if (q->queued_count > 0) {
            --q->queued_count;
        }
        if (q->active_count > 0) {
            --q->active_count;
        }
        aio_batch_account_finish(q, batch_id, true, &has_batch_n, &batch_n);
        if (out_list != NULL) {
            if (out_list->cb_count < MICROS_POSIX_AIO_MAX) {
                out_list->canceled_cbs[out_list->cb_count++] = canceled_cb;
            }
            if (
                req_n.kind != MICROS_AIO_NOTIFY_NONE
                && out_list->notify_count < MICROS_POSIX_AIO_MAX + MICROS_POSIX_AIO_LISTIO_MAX
            ) {
                out_list->notifies[out_list->notify_count++] = req_n;
            }
            if (
                has_batch_n
                && batch_n.kind != MICROS_AIO_NOTIFY_NONE
                && out_list->notify_count < MICROS_POSIX_AIO_MAX + MICROS_POSIX_AIO_LISTIO_MAX
            ) {
                out_list->notifies[out_list->notify_count++] = batch_n;
            }
        }
        ++canceled;
        if (cb_ptr != NULL) {
            break;
        }
    }
    if (saw_in_progress) {
        return MICROS_AIO_CANCEL_NOTCANCELED;
    }
    if (canceled > 0) {
        return MICROS_AIO_CANCEL_CANCELED;
    }
    return MICROS_AIO_CANCEL_ALLDONE;
}
