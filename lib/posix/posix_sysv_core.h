#ifndef MICROS_LIB_POSIX_SYSV_CORE_H
#define MICROS_LIB_POSIX_SYSV_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_SYSV_SHM_MAX = 16,
    MICROS_SYSV_SEM_MAX = 16,
    MICROS_SYSV_SEM_SET_MAX = 16,
    MICROS_SYSV_MSG_MAX = 16,
    MICROS_SYSV_PROC_MAX = 32,
    MICROS_SYSV_SEMVMX = 32767,
    MICROS_SYSV_SHM_MAX_BYTES = 262144,
    MICROS_SYSV_MSG_MAX_BYTES = 4096,
    MICROS_SYSV_MSG_DEFAULT_QBYTES = 6144,
    MICROS_SYSV_MSG_RING_BYTES = 8192,
    MICROS_SYSV_MSG_SLOT_MAX = 32,
    MICROS_SYSV_REG_BYTES = 8192,

    MICROS_SYSV_IPC_CREAT = 01000,
    MICROS_SYSV_IPC_EXCL = 02000,
    MICROS_SYSV_IPC_NOWAIT = 04000,
    MICROS_SYSV_SEM_UNDO = 010000,
    MICROS_SYSV_MSG_NOERROR = 010000,
    MICROS_SYSV_IPC_RMID = 0,
    MICROS_SYSV_IPC_SET = 1,
    MICROS_SYSV_IPC_STAT = 2,
};

#define MICROS_SYSV_REG_MAGIC UINT32_C(0x53595631)
#define MICROS_SYSV_MSG_MAGIC UINT32_C(0x53564d51)

struct micros_sysv_perm {
    uint32_t uid;
    uint32_t gid;
    uint32_t cuid;
    uint32_t cgid;
    uint32_t mode;
    uint32_t reserved;
};

struct micros_sysv_cred {
    uint32_t euid;
    uint32_t egid;
    int32_t pid;
    uint32_t reserved;
    int64_t now_sec;
};

struct micros_sysv_shm_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct micros_sysv_perm perm;
    uint64_t segsz;
    uint32_t nattch;
    int32_t cpid;
    int32_t lpid;
    uint32_t reserved;
    int64_t atime;
    int64_t dtime;
    int64_t ctime;
};

struct micros_sysv_sem_elem {
    int32_t val;
    int32_t pid;
    uint16_t ncnt;
    uint16_t zcnt;
    uint16_t undo_gen;
    uint16_t reserved;
};

struct micros_sysv_sem_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct micros_sysv_perm perm;
    uint32_t nsems;
    uint32_t wait_seq;
    int64_t otime;
    int64_t ctime;
    struct micros_sysv_sem_elem elems[MICROS_SYSV_SEM_SET_MAX];
};

struct micros_sysv_msg_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct micros_sysv_perm perm;
    uint32_t qnum;
    uint32_t qbytes;
    uint32_t cbytes;
    uint32_t wait_seq;
    int32_t lspid;
    int32_t lrpid;
    int64_t stime;
    int64_t rtime;
    int64_t ctime;
};

struct micros_sysv_registry {
    uint32_t magic;
    uint32_t ready;
    uint32_t lock;
    uint32_t next_seq;
    uint32_t attached_procs;
    uint32_t active_shm;
    uint32_t active_sem;
    uint32_t active_msg;
    int32_t attached_pids[MICROS_SYSV_PROC_MAX];
    struct micros_sysv_shm_entry shm[MICROS_SYSV_SHM_MAX];
    struct micros_sysv_sem_entry sem[MICROS_SYSV_SEM_MAX];
    struct micros_sysv_msg_entry msg[MICROS_SYSV_MSG_MAX];
};

_Static_assert(
    sizeof(struct micros_sysv_registry) <= MICROS_SYSV_REG_BYTES,
    "micros_sysv_registry exceeds MICROS_SYSV_REG_BYTES"
);

struct micros_sysv_msg_slot {
    uint32_t in_use;
    uint32_t len;
    uint32_t offset;
    uint32_t reserved;
    int64_t mtype;
    uint64_t seq;
};

struct micros_sysv_msg_ring {
    uint32_t magic;
    uint32_t ready;
    uint32_t used_bytes;
    uint32_t msg_count;
    uint64_t next_seq;
    struct micros_sysv_msg_slot slots[MICROS_SYSV_MSG_SLOT_MAX];
    uint8_t data[MICROS_SYSV_MSG_DEFAULT_QBYTES];
};

_Static_assert(
    sizeof(struct micros_sysv_msg_ring) <= MICROS_SYSV_MSG_RING_BYTES,
    "micros_sysv_msg_ring exceeds MICROS_SYSV_MSG_RING_BYTES"
);

struct micros_sysv_semop_spec {
    uint16_t sem_num;
    int16_t sem_op;
    int16_t sem_flg;
};

int32_t micros_sysv_ftok_key(uint64_t dev, uint64_t ino, int id);
void micros_sysv_registry_init(struct micros_sysv_registry *reg);
void micros_sysv_msg_ring_init(struct micros_sysv_msg_ring *ring);
bool micros_sysv_perm_check(
    const struct micros_sysv_perm *perm,
    const struct micros_sysv_cred *cred,
    uint32_t want_rwx
);
bool micros_sysv_perm_is_owner_or_root(
    const struct micros_sysv_perm *perm,
    const struct micros_sysv_cred *cred
);

/* SHM core */
int micros_sysv_shmget_core(
    struct micros_sysv_registry *reg,
    int32_t key,
    size_t size,
    int shmflg,
    const struct micros_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
);
struct micros_sysv_shm_entry *micros_sysv_shm_find(
    struct micros_sysv_registry *reg,
    int32_t shmid
);
int micros_sysv_shm_mark_rmid(
    struct micros_sysv_registry *reg,
    int32_t shmid,
    const struct micros_sysv_cred *cred,
    bool *unlink_now_out
);
int micros_sysv_shm_detach_core(
    struct micros_sysv_registry *reg,
    int32_t shmid,
    const struct micros_sysv_cred *cred,
    bool *unlink_now_out
);

/* SEM core */
int micros_sysv_semget_core(
    struct micros_sysv_registry *reg,
    int32_t key,
    int nsems,
    int semflg,
    const struct micros_sysv_cred *cred,
    int32_t *id_out
);
struct micros_sysv_sem_entry *micros_sysv_sem_find(
    struct micros_sysv_registry *reg,
    int32_t semid
);
struct micros_sysv_semop_block {
    uint16_t sem_num;
    bool is_zero;
    bool nowait;
};

/* Returns 0 on atomic apply, MICROS_POSIX_EAGAIN if would block (populating block_out), or errno. */
int micros_sysv_semop_try(
    struct micros_sysv_registry *reg,
    int32_t semid,
    const struct micros_sysv_semop_spec *sops,
    size_t nsops,
    const struct micros_sysv_cred *cred,
    const int32_t existing_undo[MICROS_SYSV_SEM_SET_MAX],
    int32_t undo_deltas_out[MICROS_SYSV_SEM_SET_MAX],
    struct micros_sysv_semop_block *block_out,
    bool *woke_out
);
int micros_sysv_sem_mark_rmid(
    struct micros_sysv_registry *reg,
    int32_t semid,
    const struct micros_sysv_cred *cred
);

/* MSG core */
int micros_sysv_msgget_core(
    struct micros_sysv_registry *reg,
    int32_t key,
    int msgflg,
    const struct micros_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
);
struct micros_sysv_msg_entry *micros_sysv_msg_find(
    struct micros_sysv_registry *reg,
    int32_t msqid
);
int micros_sysv_msgsnd_try(
    struct micros_sysv_registry *reg,
    struct micros_sysv_msg_ring *ring,
    int32_t msqid,
    int64_t mtype,
    const void *payload,
    size_t msgsz,
    const struct micros_sysv_cred *cred
);
int micros_sysv_msgrcv_try(
    struct micros_sysv_registry *reg,
    struct micros_sysv_msg_ring *ring,
    int32_t msqid,
    int64_t msgtyp,
    int msgflg,
    void *payload_out,
    size_t msgsz,
    const struct micros_sysv_cred *cred,
    int64_t *mtype_out,
    size_t *len_out
);
int micros_sysv_msg_mark_rmid(
    struct micros_sysv_registry *reg,
    int32_t msqid,
    const struct micros_sysv_cred *cred
);

#endif
