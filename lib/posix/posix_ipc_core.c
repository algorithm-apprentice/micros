#include "lib/posix/posix_ipc_core.h"

#include "lib/posix/posix_core.h"
#include "lib/runtime/memory.h"

static size_t ipc_strlen(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

int micros_posix_ipc_format_path(
    const char *name,
    const char *prefix,
    char *out,
    size_t out_cap
)
{
    size_t nlen;
    size_t plen;

    if (name == NULL || prefix == NULL || out == NULL || name[0] != '/' || name[1] == '\0') {
        return MICROS_POSIX_EINVAL;
    }
    nlen = ipc_strlen(name + 1);
    if (nlen > MICROS_POSIX_IPC_NAME_MAX) {
        return MICROS_POSIX_ENAMETOOLONG;
    }
    if ((nlen == 1 && name[1] == '.') || (nlen == 2 && name[1] == '.' && name[2] == '.')) {
        return MICROS_POSIX_EINVAL;
    }
    for (size_t i = 0; i < nlen; ++i) {
        if (name[1 + i] == '/') {
            return MICROS_POSIX_EINVAL;
        }
    }
    plen = ipc_strlen(prefix);
    if (plen + nlen + 1U > out_cap) {
        return MICROS_POSIX_ENAMETOOLONG;
    }
    (void)micros_runtime_memcpy(out, prefix, plen);
    (void)micros_runtime_memcpy(out + plen, name + 1, nlen + 1U);
    return 0;
}

int micros_posix_sem_init_state(
    struct micros_posix_sem_state *sem,
    bool pshared,
    unsigned int value
)
{
    if (sem == NULL || value > (unsigned int)MICROS_POSIX_SEM_VALUE_MAX) {
        return MICROS_POSIX_EINVAL;
    }
    (void)micros_runtime_memset(sem, 0, sizeof(*sem));
    sem->magic = MICROS_POSIX_SEM_MAGIC;
    sem->value = (int32_t)value;
    sem->waiters = 0;
    sem->pshared = pshared ? 1U : 0U;
    __atomic_store_n(&sem->ready, 1U, __ATOMIC_RELEASE);
    return 0;
}

int micros_posix_sem_destroy_state(struct micros_posix_sem_state *sem)
{
    if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_SEM_MAGIC) {
        return MICROS_POSIX_EINVAL;
    }
    if (__atomic_load_n(&sem->waiters, __ATOMIC_ACQUIRE) != 0) {
        return MICROS_POSIX_EBUSY;
    }
    __atomic_store_n(&sem->magic, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&sem->ready, 0U, __ATOMIC_RELEASE);
    return 0;
}

int micros_posix_sem_trywait_state(struct micros_posix_sem_state *sem)
{
    int32_t cur;

    if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_SEM_MAGIC) {
        return MICROS_POSIX_EINVAL;
    }
    cur = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        if (__atomic_compare_exchange_n(
                &sem->value, &cur, cur - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
            )) {
            return 0;
        }
    }
    return MICROS_POSIX_EAGAIN;
}

int micros_posix_sem_post_state(struct micros_posix_sem_state *sem)
{
    int32_t cur;

    if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_SEM_MAGIC) {
        return MICROS_POSIX_EINVAL;
    }
    cur = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
    for (;;) {
        if (cur >= MICROS_POSIX_SEM_VALUE_MAX) {
            return MICROS_POSIX_EOVERFLOW;
        }
        if (__atomic_compare_exchange_n(
                &sem->value, &cur, cur + 1, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE
            )) {
            return 0;
        }
    }
}

int micros_posix_sem_getvalue_state(struct micros_posix_sem_state *sem, int *sval)
{
    if (sem == NULL || sval == NULL
        || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_SEM_MAGIC) {
        return MICROS_POSIX_EINVAL;
    }
    *sval = (int)__atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
    return 0;
}

static void mq_lock_acquire(struct micros_posix_mq_shm *shm)
{
    while (__atomic_exchange_n(&shm->lock, 1U, __ATOMIC_ACQUIRE) != 0U) {
        while (__atomic_load_n(&shm->lock, __ATOMIC_RELAXED) != 0U) {
        }
    }
}

static void mq_lock_release(struct micros_posix_mq_shm *shm)
{
    __atomic_store_n(&shm->lock, 0U, __ATOMIC_RELEASE);
}

static struct micros_posix_mq_slot_header *mq_slot_at(
    struct micros_posix_mq_shm *shm,
    uint32_t index
)
{
    uint8_t *base = (uint8_t *)shm + MICROS_POSIX_MQ_HEADER_SIZE;

    return (struct micros_posix_mq_slot_header *)(base + (size_t)index * shm->slot_stride);
}

bool micros_posix_mq_compute_size(
    long maxmsg,
    long msgsize,
    size_t *map_bytes_out,
    uint32_t *slot_stride_out
)
{
    uint64_t stride;
    uint64_t total;
    size_t aligned;

    if (maxmsg <= 0 || maxmsg > MICROS_POSIX_MQ_MAXMSG_LIMIT || msgsize <= 0
        || msgsize > (long)(MICROS_POSIX_MQ_SHM_MAX_BYTES - MICROS_POSIX_MQ_HEADER_SIZE
                            - MICROS_POSIX_MQ_SLOT_HEADER_SIZE)) {
        return false;
    }
    stride = ((uint64_t)MICROS_POSIX_MQ_SLOT_HEADER_SIZE + (uint64_t)msgsize + 7U) & ~UINT64_C(7);
    total = (uint64_t)MICROS_POSIX_MQ_HEADER_SIZE + (uint64_t)maxmsg * stride;
    if (total > MICROS_POSIX_MQ_SHM_MAX_BYTES) {
        return false;
    }
    aligned = (size_t)((total + 4095U) & ~UINT64_C(4095));
    if (map_bytes_out != NULL) {
        *map_bytes_out = aligned;
    }
    if (slot_stride_out != NULL) {
        *slot_stride_out = (uint32_t)stride;
    }
    return true;
}

int micros_posix_mq_init_shm(
    struct micros_posix_mq_shm *shm,
    long maxmsg,
    long msgsize
)
{
    size_t map_bytes = 0;
    uint32_t stride = 0;

    if (shm == NULL || !micros_posix_mq_compute_size(maxmsg, msgsize, &map_bytes, &stride)) {
        return MICROS_POSIX_EINVAL;
    }
    (void)micros_runtime_memset(shm, 0, map_bytes);
    shm->magic = MICROS_POSIX_MQ_MAGIC;
    shm->maxmsg = (uint32_t)maxmsg;
    shm->msgsize = (uint32_t)msgsize;
    shm->slot_stride = stride;
    shm->map_bytes = (uint32_t)map_bytes;
    __atomic_store_n(&shm->ready, 1U, __ATOMIC_RELEASE);
    return 0;
}

int micros_posix_mq_try_send_ex(
    struct micros_posix_mq_shm *shm,
    const void *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    int64_t *notify_pid_out,
    uint32_t *notify_signo_out,
    uint64_t *notify_sival64_out
)
{
    bool was_empty;
    uint32_t slot_idx;

    if (notify_pid_out != NULL) {
        *notify_pid_out = 0;
    }
    if (notify_signo_out != NULL) {
        *notify_signo_out = 0;
    }
    if (notify_sival64_out != NULL) {
        *notify_sival64_out = 0;
    }
    if (shm == NULL || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC) {
        return MICROS_POSIX_EBADF;
    }
    if (msg_prio >= MICROS_POSIX_MQ_PRIO_MAX) {
        return MICROS_POSIX_EINVAL;
    }
    if (msg_len > shm->msgsize) {
        return MICROS_POSIX_EMSGSIZE;
    }
    if (msg_len != 0 && msg_ptr == NULL) {
        return MICROS_POSIX_EFAULT;
    }

    mq_lock_acquire(shm);
    if (shm->curmsgs >= shm->maxmsg) {
        mq_lock_release(shm);
        return MICROS_POSIX_EAGAIN;
    }
    was_empty = (shm->curmsgs == 0);
    slot_idx = shm->maxmsg;
    for (uint32_t i = 0; i < shm->maxmsg; ++i) {
        if (mq_slot_at(shm, i)->in_use == 0) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx >= shm->maxmsg) {
        mq_lock_release(shm);
        return MICROS_POSIX_EAGAIN;
    }
    struct micros_posix_mq_slot_header *slot = mq_slot_at(shm, slot_idx);
    uint8_t *payload = (uint8_t *)slot + MICROS_POSIX_MQ_SLOT_HEADER_SIZE;

    slot->in_use = 1U;
    slot->prio = (uint32_t)msg_prio;
    slot->len = (uint32_t)msg_len;
    slot->reserved = 0U;
    slot->seq = ++shm->next_seq;
    if (msg_len != 0) {
        (void)micros_runtime_memcpy(payload, msg_ptr, msg_len);
    }
    __atomic_store_n(&shm->curmsgs, shm->curmsgs + 1U, __ATOMIC_RELEASE);

    if (was_empty && __atomic_load_n(&shm->recv_waiters, __ATOMIC_ACQUIRE) == 0
        && shm->notify_pid != 0) {
        if (shm->notify_mode == MICROS_POSIX_MQ_NOTIFY_THREAD) {
            __atomic_fetch_add(&shm->notify_thread_seq, 1U, __ATOMIC_RELEASE);
        } else {
            if (notify_pid_out != NULL) {
                *notify_pid_out = shm->notify_pid;
            }
            if (notify_signo_out != NULL) {
                *notify_signo_out = shm->notify_signo;
            }
            if (notify_sival64_out != NULL) {
                *notify_sival64_out = shm->notify_sival64;
            }
        }
        shm->notify_pid = 0;
        shm->notify_owner_token = 0;
        shm->notify_signo = 0;
        shm->notify_sival_int = 0;
        shm->notify_mode = 0;
        shm->notify_sival64 = 0;
    }
    mq_lock_release(shm);
    return 0;
}

int micros_posix_mq_try_send(
    struct micros_posix_mq_shm *shm,
    const void *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    int64_t *notify_pid_out,
    uint32_t *notify_signo_out
)
{
    return micros_posix_mq_try_send_ex(
        shm, msg_ptr, msg_len, msg_prio, notify_pid_out, notify_signo_out, NULL
    );
}

int micros_posix_mq_try_receive(
    struct micros_posix_mq_shm *shm,
    void *msg_ptr,
    size_t msg_len,
    unsigned int *msg_prio_out,
    size_t *received_len_out
)
{
    uint32_t best_idx;

    if (shm == NULL || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC) {
        return MICROS_POSIX_EBADF;
    }
    if (msg_len < shm->msgsize) {
        return MICROS_POSIX_EMSGSIZE;
    }
    if (msg_ptr == NULL) {
        return MICROS_POSIX_EFAULT;
    }

    mq_lock_acquire(shm);
    if (shm->curmsgs == 0) {
        mq_lock_release(shm);
        return MICROS_POSIX_EAGAIN;
    }
    best_idx = shm->maxmsg;
    for (uint32_t i = 0; i < shm->maxmsg; ++i) {
        const struct micros_posix_mq_slot_header *cand = mq_slot_at(shm, i);

        if (cand->in_use == 0) {
            continue;
        }
        if (best_idx >= shm->maxmsg) {
            best_idx = i;
        } else {
            const struct micros_posix_mq_slot_header *best = mq_slot_at(shm, best_idx);

            if (cand->prio > best->prio || (cand->prio == best->prio && cand->seq < best->seq)) {
                best_idx = i;
            }
        }
    }
    if (best_idx >= shm->maxmsg) {
        mq_lock_release(shm);
        return MICROS_POSIX_EAGAIN;
    }
    struct micros_posix_mq_slot_header *slot = mq_slot_at(shm, best_idx);
    const uint8_t *payload = (const uint8_t *)slot + MICROS_POSIX_MQ_SLOT_HEADER_SIZE;
    uint32_t got_len = slot->len;
    uint32_t got_prio = slot->prio;

    if (got_len > shm->msgsize) {
        got_len = shm->msgsize;
    }
    if (got_len != 0) {
        (void)micros_runtime_memcpy(msg_ptr, payload, got_len);
    }
    slot->in_use = 0;
    slot->prio = 0;
    slot->len = 0;
    slot->seq = 0;
    __atomic_store_n(&shm->curmsgs, shm->curmsgs - 1U, __ATOMIC_RELEASE);
    mq_lock_release(shm);

    if (msg_prio_out != NULL) {
        *msg_prio_out = got_prio;
    }
    if (received_len_out != NULL) {
        *received_len_out = got_len;
    }
    return 0;
}

int micros_posix_mq_notify_set_ex(
    struct micros_posix_mq_shm *shm,
    int64_t caller_pid,
    uint64_t owner_token,
    bool register_new,
    uint32_t notify_mode,
    uint32_t signo,
    uint64_t sival64,
    int64_t *existing_pid_out,
    uint32_t *notify_seq_out,
    uint64_t *cleared_token_out
)
{
    if (existing_pid_out != NULL) {
        *existing_pid_out = 0;
    }
    if (notify_seq_out != NULL) {
        *notify_seq_out = 0;
    }
    if (cleared_token_out != NULL) {
        *cleared_token_out = 0;
    }
    if (shm == NULL || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC) {
        return MICROS_POSIX_EBADF;
    }
    mq_lock_acquire(shm);
    if (!register_new) {
        if (shm->notify_pid == caller_pid) {
            if (cleared_token_out != NULL) {
                *cleared_token_out = shm->notify_owner_token;
            }
            shm->notify_pid = 0;
            shm->notify_owner_token = 0;
            shm->notify_signo = 0;
            shm->notify_sival_int = 0;
            shm->notify_mode = 0;
            shm->notify_sival64 = 0;
        }
        mq_lock_release(shm);
        return 0;
    }
    if (shm->notify_pid != 0) {
        if (existing_pid_out != NULL) {
            *existing_pid_out = shm->notify_pid;
        }
        mq_lock_release(shm);
        return MICROS_POSIX_EBUSY;
    }
    shm->notify_pid = caller_pid;
    shm->notify_owner_token = owner_token;
    shm->notify_signo = signo;
    shm->notify_sival_int = (uint32_t)sival64;
    shm->notify_mode = notify_mode;
    shm->notify_sival64 = sival64;
    if (notify_seq_out != NULL) {
        *notify_seq_out = shm->notify_thread_seq;
    }
    mq_lock_release(shm);
    return 0;
}

int micros_posix_mq_notify_set(
    struct micros_posix_mq_shm *shm,
    int64_t caller_pid,
    uint64_t owner_token,
    bool register_new,
    uint32_t signo,
    uint32_t sival_int,
    int64_t *existing_pid_out
)
{
    uint32_t mode = signo == 0 ? MICROS_POSIX_MQ_NOTIFY_NONE : MICROS_POSIX_MQ_NOTIFY_SIGNAL;

    return micros_posix_mq_notify_set_ex(
        shm, caller_pid, owner_token, register_new, mode, signo, (uint64_t)sival_int,
        existing_pid_out, NULL, NULL
    );
}

void micros_posix_mq_reclaim_stale_notify(
    struct micros_posix_mq_shm *shm,
    int64_t dead_pid
)
{
    if (shm == NULL || dead_pid <= 0
        || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC) {
        return;
    }
    mq_lock_acquire(shm);
    if (shm->notify_pid == dead_pid) {
        shm->notify_pid = 0;
        shm->notify_owner_token = 0;
        shm->notify_signo = 0;
        shm->notify_sival_int = 0;
        shm->notify_mode = 0;
        shm->notify_sival64 = 0;
    }
    mq_lock_release(shm);
}

void micros_posix_mq_clear_owner_notify(
    struct micros_posix_mq_shm *shm,
    int64_t caller_pid,
    uint64_t owner_token
)
{
    if (shm == NULL || __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != MICROS_POSIX_MQ_MAGIC) {
        return;
    }
    mq_lock_acquire(shm);
    if (shm->notify_pid == caller_pid && shm->notify_owner_token == owner_token) {
        shm->notify_pid = 0;
        shm->notify_owner_token = 0;
        shm->notify_signo = 0;
        shm->notify_sival_int = 0;
        shm->notify_mode = 0;
        shm->notify_sival64 = 0;
    }
    mq_lock_release(shm);
}
