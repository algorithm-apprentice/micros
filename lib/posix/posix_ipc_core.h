#ifndef MICROS_LIB_POSIX_IPC_CORE_H
#define MICROS_LIB_POSIX_IPC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_POSIX_IPC_NAME_MAX = 50,
    MICROS_POSIX_SEM_VALUE_MAX = 32767,
    MICROS_POSIX_MQ_MAXMSG_LIMIT = 32,
    MICROS_POSIX_MQ_PRIO_MAX = 32,
    MICROS_POSIX_MQ_DEFAULT_MAXMSG = 10,
    MICROS_POSIX_MQ_DEFAULT_MSGSIZE = 256,
    MICROS_POSIX_MQ_SHM_MAX_BYTES = 16384,
    MICROS_POSIX_MQ_HEADER_SIZE = 128,
    MICROS_POSIX_MQ_SLOT_HEADER_SIZE = 24,
};

#define MICROS_POSIX_SEM_MAGIC UINT32_C(0x53454d31)
#define MICROS_POSIX_MQ_MAGIC UINT32_C(0x4d513031)

#define MICROS_POSIX_MQ_NOTIFY_SIGNAL UINT32_C(0)
#define MICROS_POSIX_MQ_NOTIFY_NONE UINT32_C(1)
#define MICROS_POSIX_MQ_NOTIFY_THREAD UINT32_C(2)

struct micros_posix_sem_state {
    uint32_t magic;
    uint32_t ready;
    int32_t value;
    uint32_t waiters;
    uint32_t pshared;
    uint32_t reserved[3];
};

_Static_assert(
    sizeof(struct micros_posix_sem_state) == 32,
    "micros_posix_sem_state must remain 32 bytes"
);

struct micros_posix_mq_slot_header {
    uint32_t in_use;
    uint32_t prio;
    uint32_t len;
    uint32_t reserved;
    uint64_t seq;
};

_Static_assert(
    sizeof(struct micros_posix_mq_slot_header) == MICROS_POSIX_MQ_SLOT_HEADER_SIZE,
    "micros_posix_mq_slot_header must remain 24 bytes"
);

struct micros_posix_mq_shm {
    uint32_t magic;
    uint32_t ready;
    uint32_t lock;
    uint32_t maxmsg;
    uint32_t msgsize;
    uint32_t slot_stride;
    uint32_t curmsgs;
    uint32_t recv_waiters;
    uint64_t next_seq;
    int64_t notify_pid;
    uint64_t notify_owner_token;
    uint32_t notify_signo;
    uint32_t notify_sival_int;
    uint32_t map_bytes;
    uint32_t notify_mode;
    uint32_t notify_thread_seq;
    uint32_t notify_reserved;
    uint64_t notify_sival64;
    uint32_t reserved[10];
};

_Static_assert(
    sizeof(struct micros_posix_mq_shm) == MICROS_POSIX_MQ_HEADER_SIZE,
    "micros_posix_mq_shm header must remain 128 bytes"
);

int micros_posix_ipc_format_path(
    const char *name,
    const char *prefix,
    char *out,
    size_t out_cap
);

int micros_posix_sem_init_state(
    struct micros_posix_sem_state *sem,
    bool pshared,
    unsigned int value
);

int micros_posix_sem_destroy_state(struct micros_posix_sem_state *sem);
int micros_posix_sem_trywait_state(struct micros_posix_sem_state *sem);
int micros_posix_sem_post_state(struct micros_posix_sem_state *sem);
int micros_posix_sem_getvalue_state(struct micros_posix_sem_state *sem, int *sval);

bool micros_posix_mq_compute_size(
    long maxmsg,
    long msgsize,
    size_t *map_bytes_out,
    uint32_t *slot_stride_out
);

int micros_posix_mq_init_shm(
    struct micros_posix_mq_shm *shm,
    long maxmsg,
    long msgsize
);

int micros_posix_mq_try_send(
    struct micros_posix_mq_shm *shm,
    const void *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    int64_t *notify_pid_out,
    uint32_t *notify_signo_out
);

int micros_posix_mq_try_send_ex(
    struct micros_posix_mq_shm *shm,
    const void *msg_ptr,
    size_t msg_len,
    unsigned int msg_prio,
    int64_t *notify_pid_out,
    uint32_t *notify_signo_out,
    uint64_t *notify_sival64_out
);

int micros_posix_mq_try_receive(
    struct micros_posix_mq_shm *shm,
    void *msg_ptr,
    size_t msg_len,
    unsigned int *msg_prio_out,
    size_t *received_len_out
);

int micros_posix_mq_notify_set(
    struct micros_posix_mq_shm *shm,
    int64_t caller_pid,
    uint64_t owner_token,
    bool register_new,
    uint32_t signo,
    uint32_t sival_int,
    int64_t *existing_pid_out
);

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
);

void micros_posix_mq_reclaim_stale_notify(
    struct micros_posix_mq_shm *shm,
    int64_t dead_pid
);

void micros_posix_mq_clear_owner_notify(
    struct micros_posix_mq_shm *shm,
    int64_t caller_pid,
    uint64_t owner_token
);

#endif
