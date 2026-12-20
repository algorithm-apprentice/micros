#ifndef PLIBC_LIB_POSIX_SYSV_CORE_H
#define PLIBC_LIB_POSIX_SYSV_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_SYSV_SHM_MAX = 16,
    PLIBC_SYSV_SEM_MAX = 16,
    PLIBC_SYSV_SEM_SET_MAX = 16,
    PLIBC_SYSV_MSG_MAX = 16,
    PLIBC_SYSV_PROC_MAX = 32,
    PLIBC_SYSV_SEMVMX = 32767,
    PLIBC_SYSV_SHM_MAX_BYTES = 262144,
    PLIBC_SYSV_MSG_MAX_BYTES = 4096,
    PLIBC_SYSV_MSG_DEFAULT_QBYTES = 6144,
    PLIBC_SYSV_MSG_RING_BYTES = 8192,
    PLIBC_SYSV_MSG_SLOT_MAX = 32,
    PLIBC_SYSV_REG_BYTES = 8192,

    PLIBC_SYSV_IPC_CREAT = 01000,
    PLIBC_SYSV_IPC_EXCL = 02000,
    PLIBC_SYSV_IPC_NOWAIT = 04000,
    PLIBC_SYSV_SEM_UNDO = 010000,
    PLIBC_SYSV_MSG_NOERROR = 010000,
    PLIBC_SYSV_IPC_RMID = 0,
    PLIBC_SYSV_IPC_SET = 1,
    PLIBC_SYSV_IPC_STAT = 2,
};

#define PLIBC_SYSV_REG_MAGIC UINT32_C(0x53595631)
#define PLIBC_SYSV_MSG_MAGIC UINT32_C(0x53564d51)

struct plibc_sysv_perm {
    uint32_t uid;
    uint32_t gid;
    uint32_t cuid;
    uint32_t cgid;
    uint32_t mode;
    uint32_t reserved;
};

struct plibc_sysv_cred {
    uint32_t euid;
    uint32_t egid;
    int32_t pid;
    uint32_t reserved;
    int64_t now_sec;
};

struct plibc_sysv_shm_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct plibc_sysv_perm perm;
    uint64_t segsz;
    uint32_t nattch;
    int32_t cpid;
    int32_t lpid;
    uint32_t reserved;
    int64_t atime;
    int64_t dtime;
    int64_t ctime;
};

struct plibc_sysv_sem_elem {
    int32_t val;
    int32_t pid;
    uint16_t ncnt;
    uint16_t zcnt;
    uint16_t undo_gen;
    uint16_t reserved;
};

struct plibc_sysv_sem_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct plibc_sysv_perm perm;
    uint32_t nsems;
    uint32_t wait_seq;
    int64_t otime;
    int64_t ctime;
    struct plibc_sysv_sem_elem elems[PLIBC_SYSV_SEM_SET_MAX];
};

struct plibc_sysv_msg_entry {
    uint32_t in_use;
    uint32_t removed;
    int32_t id;
    int32_t key;
    struct plibc_sysv_perm perm;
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

struct plibc_sysv_registry {
    uint32_t magic;
    uint32_t ready;
    uint32_t lock;
    uint32_t next_seq;
    uint32_t attached_procs;
    uint32_t active_shm;
    uint32_t active_sem;
    uint32_t active_msg;
    int32_t attached_pids[PLIBC_SYSV_PROC_MAX];
    struct plibc_sysv_shm_entry shm[PLIBC_SYSV_SHM_MAX];
    struct plibc_sysv_sem_entry sem[PLIBC_SYSV_SEM_MAX];
    struct plibc_sysv_msg_entry msg[PLIBC_SYSV_MSG_MAX];
};

_Static_assert(
    sizeof(struct plibc_sysv_registry) <= PLIBC_SYSV_REG_BYTES,
    "plibc_sysv_registry exceeds PLIBC_SYSV_REG_BYTES"
);

struct plibc_sysv_msg_slot {
    uint32_t in_use;
    uint32_t len;
    uint32_t offset;
    uint32_t reserved;
    int64_t mtype;
    uint64_t seq;
};

struct plibc_sysv_msg_ring {
    uint32_t magic;
    uint32_t ready;
    uint32_t used_bytes;
    uint32_t msg_count;
    uint64_t next_seq;
    struct plibc_sysv_msg_slot slots[PLIBC_SYSV_MSG_SLOT_MAX];
    uint8_t data[PLIBC_SYSV_MSG_DEFAULT_QBYTES];
};

_Static_assert(
    sizeof(struct plibc_sysv_msg_ring) <= PLIBC_SYSV_MSG_RING_BYTES,
    "plibc_sysv_msg_ring exceeds PLIBC_SYSV_MSG_RING_BYTES"
);

struct plibc_sysv_semop_spec {
    uint16_t sem_num;
    int16_t sem_op;
    int16_t sem_flg;
};

int32_t plibc_sysv_ftok_key(uint64_t dev, uint64_t ino, int id);
void plibc_sysv_registry_init(struct plibc_sysv_registry *reg);
void plibc_sysv_msg_ring_init(struct plibc_sysv_msg_ring *ring);
bool plibc_sysv_perm_check(
    const struct plibc_sysv_perm *perm,
    const struct plibc_sysv_cred *cred,
    uint32_t want_rwx
);
bool plibc_sysv_perm_is_owner_or_root(
    const struct plibc_sysv_perm *perm,
    const struct plibc_sysv_cred *cred
);

/* SHM core */
int plibc_sysv_shmget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    size_t size,
    int shmflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
);
struct plibc_sysv_shm_entry *plibc_sysv_shm_find(
    struct plibc_sysv_registry *reg,
    int32_t shmid
);
int plibc_sysv_shm_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t shmid,
    const struct plibc_sysv_cred *cred,
    bool *unlink_now_out
);
int plibc_sysv_shm_detach_core(
    struct plibc_sysv_registry *reg,
    int32_t shmid,
    const struct plibc_sysv_cred *cred,
    bool *unlink_now_out
);

/* SEM core */
int plibc_sysv_semget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    int nsems,
    int semflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out
);
struct plibc_sysv_sem_entry *plibc_sysv_sem_find(
    struct plibc_sysv_registry *reg,
    int32_t semid
);
struct plibc_sysv_semop_block {
    uint16_t sem_num;
    bool is_zero;
    bool nowait;
};

/* Returns 0 on atomic apply, PLIBC_EAGAIN if would block (populating block_out), or errno. */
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
);
int plibc_sysv_sem_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t semid,
    const struct plibc_sysv_cred *cred
);

/* MSG core */
int plibc_sysv_msgget_core(
    struct plibc_sysv_registry *reg,
    int32_t key,
    int msgflg,
    const struct plibc_sysv_cred *cred,
    int32_t *id_out,
    bool *created_out
);
struct plibc_sysv_msg_entry *plibc_sysv_msg_find(
    struct plibc_sysv_registry *reg,
    int32_t msqid
);
int plibc_sysv_msgsnd_try(
    struct plibc_sysv_registry *reg,
    struct plibc_sysv_msg_ring *ring,
    int32_t msqid,
    int64_t mtype,
    const void *payload,
    size_t msgsz,
    const struct plibc_sysv_cred *cred
);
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
);
int plibc_sysv_msg_mark_rmid(
    struct plibc_sysv_registry *reg,
    int32_t msqid,
    const struct plibc_sysv_cred *cred
);

#endif
