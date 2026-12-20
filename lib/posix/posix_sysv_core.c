#include "lib/posix/posix_sysv_core.h"
#include "lib/posix/posix_core.h"

#include <string.h>

static int32_t sysv_alloc_id(struct plibc_sysv_registry *reg, uint32_t slot)
{
    uint32_t seq = reg->next_seq++;

    if (seq == 0U || seq >= 0x7fffffU) {
        reg->next_seq = 2U;
        seq = 1U;
    }
    return (int32_t)((seq << 8) | (slot & 0xffU));
}

int32_t plibc_sysv_ftok_key(uint64_t dev, uint64_t ino, int id)
{
    uint32_t k = (((uint32_t)(id & 0xff)) << 24)
        | (((uint32_t)(dev & 0xffU)) << 16)
        | ((uint32_t)(ino & 0xffffU));
    int32_t key = (int32_t)k;

    if (key == 0 || key == -1) {
        key = 1;
    }
    return key;
}

void plibc_sysv_registry_init(struct plibc_sysv_registry *reg)
{
    if (reg == NULL) {
        return;
    }
    memset(reg, 0, sizeof(*reg));
    reg->next_seq = 1U;
    reg->magic = PLIBC_SYSV_REG_MAGIC;
    __atomic_store_n(&reg->ready, 1U, __ATOMIC_RELEASE);
}

void plibc_sysv_msg_ring_init(struct plibc_sysv_msg_ring *ring)
{
    if (ring == NULL) {
        return;
    }
    memset(ring, 0, sizeof(*ring));
    ring->next_seq = 1U;
    ring->magic = PLIBC_SYSV_MSG_MAGIC;
    __atomic_store_n(&ring->ready, 1U, __ATOMIC_RELEASE);
}

bool plibc_sysv_perm_is_owner_or_root(
    const struct plibc_sysv_perm *perm,
    const struct plibc_sysv_cred *cred
)
{
    if (perm == NULL || cred == NULL) {
        return false;
    }
    return cred->euid == 0U || cred->euid == perm->uid || cred->euid == perm->cuid;
}

bool plibc_sysv_perm_check(
    const struct plibc_sysv_perm *perm,
    const struct plibc_sysv_cred *cred,
    uint32_t want_rwx
)
{
    uint32_t bits;

    if (perm == NULL || cred == NULL) {
        return false;
    }
    if (want_rwx == 0U || cred->euid == 0U) {
        return true;
    }
    if (cred->euid == perm->uid || cred->euid == perm->cuid) {
        bits = (perm->mode >> 6) & 7U;
    } else if (cred->egid == perm->gid || cred->egid == perm->cgid) {
        bits = (perm->mode >> 3) & 7U;
    } else {
        bits = perm->mode & 7U;
    }
    return (bits & want_rwx) == want_rwx;
}

static uint32_t sysv_mode_to_want(int flags)
{
    uint32_t m = (uint32_t)(flags & 0777);
    uint32_t want = 0U;

    if ((m & 0444U) != 0U) {
        want |= 4U;
    }
    if ((m & 0222U) != 0U) {
        want |= 2U;
    }
    return want;
}

/* ==================== SHM ==================== */

struct plibc_sysv_shm_entry *plibc_sysv_shm_find(
    struct plibc_sysv_registry *reg,
    int32_t shmid
)
{
    uint32_t slot;

    if (reg == NULL || shmid <= 0) {
        return NULL;
    }
    slot = (uint32_t)shmid & 0xffU;
    if (slot >= PLIBC_SYSV_SHM_MAX) {
        return NULL;
    }
    if (!reg->shm[slot].in_use || reg->shm[slot].id != shmid) {
        return NULL;
    }
    return &reg->shm[slot];
}

int plibc_sysv_shmget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    size_t size,
    int shmflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
)
{
    int free_slot = -1;

    if (reg == NULL || cred == NULL || id_out == NULL || created_out == NULL) {
        return PLIBC_EINVAL;
    }
    *created_out = false;
    if (key != 0) {
        for (uint32_t i = 0; i < PLIBC_SYSV_SHM_MAX; ++i) {
            struct plibc_sysv_shm_entry *e = &reg->shm[i];

            if (e->in_use && !e->removed && e->key == key) {
                if ((shmflg & (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL))
                    == (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL)) {
                    return PLIBC_EEXIST;
                }
                if (size > e->segsz) {
                    return PLIBC_EINVAL;
                }
                if (!plibc_sysv_perm_check(&e->perm, cred, sysv_mode_to_want(shmflg))) {
                    return PLIBC_EACCES;
                }
                *id_out = e->id;
                return 0;
            }
        }
        if ((shmflg & PLIBC_SYSV_IPC_CREAT) == 0) {
            return PLIBC_ENOENT;
        }
    }
    if (size == 0U || size > PLIBC_SYSV_SHM_MAX_BYTES) {
        return PLIBC_EINVAL;
    }
    for (uint32_t i = 0; i < PLIBC_SYSV_SHM_MAX; ++i) {
        if (!reg->shm[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        return PLIBC_ENOSPC;
    }
    {
        struct plibc_sysv_shm_entry *e = &reg->shm[free_slot];

        memset(e, 0, sizeof(*e));
        e->in_use = 1U;
        e->id = sysv_alloc_id(reg, (uint32_t)free_slot);
        e->key = key;
        e->perm.uid = cred->euid;
        e->perm.gid = cred->egid;
        e->perm.cuid = cred->euid;
        e->perm.cgid = cred->egid;
        e->perm.mode = (uint32_t)(shmflg & 0777);
        e->segsz = size;
        e->cpid = cred->pid;
        e->ctime = cred->now_sec;
        ++reg->active_shm;
        *id_out = e->id;
        *created_out = true;
    }
    return 0;
}

int plibc_sysv_shm_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t shmid,
    const struct plibc_sysv_cred *cred,
    bool *unlink_now_out
)
{
    struct plibc_sysv_shm_entry *e = plibc_sysv_shm_find(reg, shmid);

    if (unlink_now_out != NULL) {
        *unlink_now_out = false;
    }
    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (!plibc_sysv_perm_is_owner_or_root(&e->perm, cred)) {
        return PLIBC_EPERM;
    }
    e->removed = 1U;
    e->key = 0;
    if (e->nattch == 0U) {
        memset(e, 0, sizeof(*e));
        if (reg->active_shm > 0U) {
            --reg->active_shm;
        }
        if (unlink_now_out != NULL) {
            *unlink_now_out = true;
        }
    }
    return 0;
}

int plibc_sysv_shm_detach_core(
    struct plibc_sysv_registry *reg,
    int32_t shmid,
    const struct plibc_sysv_cred *cred,
    bool *unlink_now_out
)
{
    struct plibc_sysv_shm_entry *e = plibc_sysv_shm_find(reg, shmid);

    if (unlink_now_out != NULL) {
        *unlink_now_out = false;
    }
    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (e->nattch > 0U) {
        --e->nattch;
    }
    e->lpid = cred->pid;
    e->dtime = cred->now_sec;
    if (e->removed && e->nattch == 0U) {
        memset(e, 0, sizeof(*e));
        if (reg->active_shm > 0U) {
            --reg->active_shm;
        }
        if (unlink_now_out != NULL) {
            *unlink_now_out = true;
        }
    }
    return 0;
}

/* ==================== SEM ==================== */

struct plibc_sysv_sem_entry *plibc_sysv_sem_find(
    struct plibc_sysv_registry *reg,
    int32_t semid
)
{
    uint32_t slot;

    if (reg == NULL || semid <= 0) {
        return NULL;
    }
    slot = (uint32_t)semid & 0xffU;
    if (slot >= PLIBC_SYSV_SEM_MAX) {
        return NULL;
    }
    if (!reg->sem[slot].in_use || reg->sem[slot].removed || reg->sem[slot].id != semid) {
        return NULL;
    }
    return &reg->sem[slot];
}

int plibc_sysv_semget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    int nsems,
    int semflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out
)
{
    int free_slot = -1;

    if (reg == NULL || cred == NULL || id_out == NULL || nsems < 0) {
        return PLIBC_EINVAL;
    }
    if (key != 0) {
        for (uint32_t i = 0; i < PLIBC_SYSV_SEM_MAX; ++i) {
            struct plibc_sysv_sem_entry *e = &reg->sem[i];

            if (e->in_use && !e->removed && e->key == key) {
                if ((semflg & (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL))
                    == (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL)) {
                    return PLIBC_EEXIST;
                }
                if (nsems > 0 && (uint32_t)nsems > e->nsems) {
                    return PLIBC_EINVAL;
                }
                if (!plibc_sysv_perm_check(&e->perm, cred, sysv_mode_to_want(semflg))) {
                    return PLIBC_EACCES;
                }
                *id_out = e->id;
                return 0;
            }
        }
        if ((semflg & PLIBC_SYSV_IPC_CREAT) == 0) {
            return PLIBC_ENOENT;
        }
    }
    if (nsems <= 0 || nsems > PLIBC_SYSV_SEM_SET_MAX) {
        return PLIBC_EINVAL;
    }
    for (uint32_t i = 0; i < PLIBC_SYSV_SEM_MAX; ++i) {
        if (!reg->sem[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        return PLIBC_ENOSPC;
    }
    {
        struct plibc_sysv_sem_entry *e = &reg->sem[free_slot];

        memset(e, 0, sizeof(*e));
        e->in_use = 1U;
        e->id = sysv_alloc_id(reg, (uint32_t)free_slot);
        e->key = key;
        e->perm.uid = cred->euid;
        e->perm.gid = cred->egid;
        e->perm.cuid = cred->euid;
        e->perm.cgid = cred->egid;
        e->perm.mode = (uint32_t)(semflg & 0777);
        e->nsems = (uint32_t)nsems;
        e->ctime = cred->now_sec;
        ++reg->active_sem;
        *id_out = e->id;
    }
    return 0;
}

int plibc_sysv_semop_try(
    struct plibc_sysv_registry *reg,
    int32_t semid,
    const struct plibc_sysv_semop_spec *sops,
    size_t nsops,
    const struct plibc_sysv_cred *cred,
    const int32_t existing_undo[PLIBC_SYSV_SEM_SET_MAX],
    int32_t undo_deltas_out[PLIBC_SYSV_SEM_SET_MAX],
    struct plibc_sysv_semop_block *block_out,
    bool *woke_out
)
{
    struct plibc_sysv_sem_entry *e;
    int32_t sim[PLIBC_SYSV_SEM_SET_MAX];
    bool touched[PLIBC_SYSV_SEM_SET_MAX];
    int32_t undos[PLIBC_SYSV_SEM_SET_MAX];
    uint32_t want_perm = 0U;
    bool changed = false;

    if (woke_out != NULL) {
        *woke_out = false;
    }
    if (block_out != NULL) {
        memset(block_out, 0, sizeof(*block_out));
    }
    if (reg == NULL || sops == NULL || cred == NULL) {
        return PLIBC_EINVAL;
    }
    if (nsops == 0U) {
        return 0;
    }
    if (nsops > PLIBC_SYSV_SEM_SET_MAX * 2U) {
        return PLIBC_E2BIG;
    }
    e = plibc_sysv_sem_find(reg, semid);
    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    for (size_t i = 0; i < nsops; ++i) {
        if (sops[i].sem_num >= e->nsems) {
            return PLIBC_EFBIG;
        }
        want_perm |= (sops[i].sem_op != 0) ? 2U : 4U;
    }
    if (!plibc_sysv_perm_check(&e->perm, cred, want_perm)) {
        return PLIBC_EACCES;
    }
    memset(touched, 0, sizeof(touched));
    memset(undos, 0, sizeof(undos));
    for (uint32_t j = 0; j < e->nsems; ++j) {
        sim[j] = e->elems[j].val;
    }
    for (size_t i = 0; i < nsops; ++i) {
        uint16_t num = sops[i].sem_num;
        int32_t op = (int32_t)sops[i].sem_op;

        if (op > 0) {
            if (sim[num] > PLIBC_SYSV_SEMVMX - op) {
                return PLIBC_ERANGE;
            }
            sim[num] += op;
            touched[num] = true;
            if ((sops[i].sem_flg & PLIBC_SYSV_SEM_UNDO) != 0) {
                undos[num] -= op;
            }
        } else if (op < 0) {
            int32_t need = -op;

            if (sim[num] < need) {
                if (block_out != NULL) {
                    block_out->sem_num = num;
                    block_out->is_zero = false;
                    block_out->nowait = (sops[i].sem_flg & PLIBC_SYSV_IPC_NOWAIT) != 0;
                }
                return PLIBC_EAGAIN;
            }
            sim[num] -= need;
            touched[num] = true;
            if ((sops[i].sem_flg & PLIBC_SYSV_SEM_UNDO) != 0) {
                undos[num] += need;
            }
        } else {
            if (sim[num] != 0) {
                if (block_out != NULL) {
                    block_out->sem_num = num;
                    block_out->is_zero = true;
                    block_out->nowait = (sops[i].sem_flg & PLIBC_SYSV_IPC_NOWAIT) != 0;
                }
                return PLIBC_EAGAIN;
            }
        }
    }
    /* Validate SEM_UNDO range atomically before mutating semaphore values. */
    for (uint32_t j = 0; j < e->nsems; ++j) {
        if (undos[j] != 0) {
            int64_t base = existing_undo != NULL ? (int64_t)existing_undo[j] : 0;
            int64_t next_adj = base + (int64_t)undos[j];

            if (next_adj < -(int64_t)PLIBC_SYSV_SEMVMX || next_adj > (int64_t)PLIBC_SYSV_SEMVMX) {
                return PLIBC_ERANGE;
            }
        }
    }
    for (uint32_t j = 0; j < e->nsems; ++j) {
        if (touched[j]) {
            if (e->elems[j].val != sim[j]) {
                changed = true;
            }
            e->elems[j].val = sim[j];
            e->elems[j].pid = cred->pid;
        }
        if (undo_deltas_out != NULL) {
            undo_deltas_out[j] = undos[j];
        }
    }
    e->otime = cred->now_sec;
    if (changed) {
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
        if (woke_out != NULL) {
            *woke_out = true;
        }
    }
    return 0;
}

int plibc_sysv_sem_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t semid,
    const struct plibc_sysv_cred *cred
)
{
    struct plibc_sysv_sem_entry *e = plibc_sysv_sem_find(reg, semid);

    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (!plibc_sysv_perm_is_owner_or_root(&e->perm, cred)) {
        return PLIBC_EPERM;
    }
    e->removed = 1U;
    e->in_use = 0U;
    e->key = 0;
    __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
    if (reg->active_sem > 0U) {
        --reg->active_sem;
    }
    return 0;
}

/* ==================== MSG ==================== */

struct plibc_sysv_msg_entry *plibc_sysv_msg_find(
    struct plibc_sysv_registry *reg,
    int32_t msqid
)
{
    uint32_t slot;

    if (reg == NULL || msqid <= 0) {
        return NULL;
    }
    slot = (uint32_t)msqid & 0xffU;
    if (slot >= PLIBC_SYSV_MSG_MAX) {
        return NULL;
    }
    if (!reg->msg[slot].in_use || reg->msg[slot].removed || reg->msg[slot].id != msqid) {
        return NULL;
    }
    return &reg->msg[slot];
}

int plibc_sysv_msgget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    int msgflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
)
{
    int free_slot = -1;

    if (reg == NULL || cred == NULL || id_out == NULL || created_out == NULL) {
        return PLIBC_EINVAL;
    }
    *created_out = false;
    if (key != 0) {
        for (uint32_t i = 0; i < PLIBC_SYSV_MSG_MAX; ++i) {
            struct plibc_sysv_msg_entry *e = &reg->msg[i];

            if (e->in_use && !e->removed && e->key == key) {
                if ((msgflg & (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL))
                    == (PLIBC_SYSV_IPC_CREAT | PLIBC_SYSV_IPC_EXCL)) {
                    return PLIBC_EEXIST;
                }
                if (!plibc_sysv_perm_check(&e->perm, cred, sysv_mode_to_want(msgflg))) {
                    return PLIBC_EACCES;
                }
                *id_out = e->id;
                return 0;
            }
        }
        if ((msgflg & PLIBC_SYSV_IPC_CREAT) == 0) {
            return PLIBC_ENOENT;
        }
    }
    for (uint32_t i = 0; i < PLIBC_SYSV_MSG_MAX; ++i) {
        if (!reg->msg[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        return PLIBC_ENOSPC;
    }
    {
        struct plibc_sysv_msg_entry *e = &reg->msg[free_slot];

        memset(e, 0, sizeof(*e));
        e->in_use = 1U;
        e->id = sysv_alloc_id(reg, (uint32_t)free_slot);
        e->key = key;
        e->perm.uid = cred->euid;
        e->perm.gid = cred->egid;
        e->perm.cuid = cred->euid;
        e->perm.cgid = cred->egid;
        e->perm.mode = (uint32_t)(msgflg & 0777);
        e->qbytes = PLIBC_SYSV_MSG_DEFAULT_QBYTES;
        e->ctime = cred->now_sec;
        ++reg->active_msg;
        *id_out = e->id;
        *created_out = true;
    }
    return 0;
}

static void sysv_msg_ring_compact(struct plibc_sysv_msg_ring *ring)
{
    uint32_t cursor = 0U;
    uint32_t done = 0U;

    _Static_assert(PLIBC_SYSV_MSG_SLOT_MAX <= 32, "done bitmask width");
    /* Compact remaining slots in ascending offset order so memmove never overwrites live data. */
    for (;;) {
        int best = -1;
        uint32_t best_off = UINT32_MAX;

        for (uint32_t i = 0; i < PLIBC_SYSV_MSG_SLOT_MAX; ++i) {
            if (
                (done & (1U << i)) == 0U
                && ring->slots[i].in_use
                && ring->slots[i].offset < best_off
            ) {
                best_off = ring->slots[i].offset;
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        done |= (1U << (uint32_t)best);
        {
            struct plibc_sysv_msg_slot *s = &ring->slots[best];

            if (s->len > 0U && s->offset > cursor) {
                memmove(&ring->data[cursor], &ring->data[s->offset], s->len);
            }
            s->offset = cursor;
            cursor += s->len;
        }
    }
    ring->used_bytes = cursor;
}

int plibc_sysv_msgsnd_try(
    struct plibc_sysv_registry *reg,
    struct plibc_sysv_msg_ring *ring,
    int32_t msqid,
    int64_t mtype,
    const void *payload,
    size_t msgsz,
    const struct plibc_sysv_cred *cred
)
{
    struct plibc_sysv_msg_entry *e;
    int free_slot = -1;

    if (reg == NULL || ring == NULL || cred == NULL || mtype <= 0) {
        return PLIBC_EINVAL;
    }
    if (msgsz > PLIBC_SYSV_MSG_MAX_BYTES || (msgsz > 0U && payload == NULL)) {
        return PLIBC_EINVAL;
    }
    e = plibc_sysv_msg_find(reg, msqid);
    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (!plibc_sysv_perm_check(&e->perm, cred, 2U)) {
        return PLIBC_EACCES;
    }
    if (ring->msg_count >= PLIBC_SYSV_MSG_SLOT_MAX
        || e->cbytes + msgsz > e->qbytes
        || ring->used_bytes + msgsz > PLIBC_SYSV_MSG_DEFAULT_QBYTES) {
        return PLIBC_EAGAIN;
    }
    for (uint32_t i = 0; i < PLIBC_SYSV_MSG_SLOT_MAX; ++i) {
        if (!ring->slots[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        return PLIBC_EAGAIN;
    }
    if (msgsz > 0U) {
        memcpy(&ring->data[ring->used_bytes], payload, msgsz);
    }
    ring->slots[free_slot] = (struct plibc_sysv_msg_slot){
        .in_use = 1U,
        .len = (uint32_t)msgsz,
        .offset = ring->used_bytes,
        .mtype = mtype,
        .seq = ring->next_seq++,
    };
    ring->used_bytes += (uint32_t)msgsz;
    ++ring->msg_count;
    ++e->qnum;
    e->cbytes += (uint32_t)msgsz;
    e->lspid = cred->pid;
    e->stime = cred->now_sec;
    __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
    return 0;
}

int plibc_sysv_msgrcv_try(
    struct plibc_sysv_registry *reg,
    struct plibc_sysv_msg_ring *ring,
    int32_t msqid,
    int64_t msgtyp,
    int msgflg,
    void *payload_out,
    size_t msgsz,
    const struct plibc_sysv_cred *cred,
    int64_t *mtype_out,
    size_t *len_out
)
{
    struct plibc_sysv_msg_entry *e;
    int match = -1;

    if (reg == NULL || ring == NULL || cred == NULL || mtype_out == NULL || len_out == NULL) {
        return PLIBC_EINVAL;
    }
    if (msgsz > 0U && payload_out == NULL) {
        return PLIBC_EINVAL;
    }
    e = plibc_sysv_msg_find(reg, msqid);
    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (!plibc_sysv_perm_check(&e->perm, cred, 4U)) {
        return PLIBC_EACCES;
    }
    for (uint32_t i = 0; i < PLIBC_SYSV_MSG_SLOT_MAX; ++i) {
        const struct plibc_sysv_msg_slot *s = &ring->slots[i];

        if (!s->in_use) {
            continue;
        }
        if (msgtyp == 0) {
            if (match < 0 || s->seq < ring->slots[match].seq) {
                match = (int)i;
            }
        } else if (msgtyp > 0) {
            if (s->mtype == msgtyp && (match < 0 || s->seq < ring->slots[match].seq)) {
                match = (int)i;
            }
        } else {
            uint64_t limit = (msgtyp == INT64_MIN)
                ? (uint64_t)INT64_MAX + 1U : (uint64_t)(-msgtyp);

            if ((uint64_t)s->mtype <= limit) {
                if (
                    match < 0
                    || s->mtype < ring->slots[match].mtype
                    || (s->mtype == ring->slots[match].mtype && s->seq < ring->slots[match].seq)
                ) {
                    match = (int)i;
                }
            }
        }
    }
    if (match < 0) {
        return PLIBC_ENOMSG;
    }
    {
        struct plibc_sysv_msg_slot *s = &ring->slots[match];
        size_t copy_len = s->len;

        if (s->len > msgsz) {
            if ((msgflg & PLIBC_SYSV_MSG_NOERROR) == 0) {
                return PLIBC_E2BIG;
            }
            copy_len = msgsz;
        }
        if (copy_len > 0U) {
            memcpy(payload_out, &ring->data[s->offset], copy_len);
        }
        *mtype_out = s->mtype;
        *len_out = copy_len;
        if (e->cbytes >= s->len) {
            e->cbytes -= s->len;
        } else {
            e->cbytes = 0U;
        }
        if (e->qnum > 0U) {
            --e->qnum;
        }
        if (ring->msg_count > 0U) {
            --ring->msg_count;
        }
        memset(s, 0, sizeof(*s));
        sysv_msg_ring_compact(ring);
        e->lrpid = cred->pid;
        e->rtime = cred->now_sec;
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
    }
    return 0;
}

int plibc_sysv_msg_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t msqid,
    const struct plibc_sysv_cred *cred
)
{
    struct plibc_sysv_msg_entry *e = plibc_sysv_msg_find(reg, msqid);

    if (e == NULL) {
        return PLIBC_EINVAL;
    }
    if (!plibc_sysv_perm_is_owner_or_root(&e->perm, cred)) {
        return PLIBC_EPERM;
    }
    e->removed = 1U;
    e->in_use = 0U;
    e->key = 0;
    __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
    if (reg->active_msg > 0U) {
        --reg->active_msg;
    }
    return 0;
}
