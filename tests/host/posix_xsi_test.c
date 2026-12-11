#include "lib/posix/posix_core.h"
#include "lib/posix/posix_sysv_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static int test_ftok_and_perms(void)
{
    struct micros_sysv_perm perm = {
        .uid = 1000,
        .gid = 1000,
        .cuid = 1000,
        .cgid = 1000,
        .mode = 0640,
    };
    struct micros_sysv_cred owner = {.euid = 1000, .egid = 1000, .pid = 10, .now_sec = 100};
    struct micros_sysv_cred group = {.euid = 2000, .egid = 1000, .pid = 11, .now_sec = 100};
    struct micros_sysv_cred other = {.euid = 2000, .egid = 2000, .pid = 12, .now_sec = 100};
    struct micros_sysv_cred root = {.euid = 0, .egid = 0, .pid = 1, .now_sec = 100};

    CHECK(micros_sysv_ftok_key(1, 42, 'A') != -1);
    CHECK(micros_sysv_ftok_key(1, 42, 'A') != 0);
    CHECK(micros_sysv_ftok_key(1, 42, 'A') == micros_sysv_ftok_key(1, 42, 'A'));
    CHECK(micros_sysv_ftok_key(1, 42, 'A') != micros_sysv_ftok_key(1, 42, 'B'));
    CHECK(micros_sysv_ftok_key(0, 0, 0) == 1); /* never 0 or -1 */

    CHECK(micros_sysv_perm_check(&perm, &owner, 6U));
    CHECK(micros_sysv_perm_check(&perm, &group, 4U));
    CHECK(!micros_sysv_perm_check(&perm, &group, 2U));
    CHECK(!micros_sysv_perm_check(&perm, &other, 4U));
    CHECK(micros_sysv_perm_check(&perm, &root, 6U));
    CHECK(micros_sysv_perm_is_owner_or_root(&perm, &owner));
    CHECK(micros_sysv_perm_is_owner_or_root(&perm, &root));
    CHECK(!micros_sysv_perm_is_owner_or_root(&perm, &group));
    return 0;
}

static int test_shm_core(void)
{
    struct micros_sysv_registry *reg = (struct micros_sysv_registry *)calloc(1, sizeof(*reg));
    struct micros_sysv_cred cred = {.euid = 1000, .egid = 1000, .pid = 20, .now_sec = 500};
    struct micros_sysv_cred other = {.euid = 2000, .egid = 2000, .pid = 21, .now_sec = 501};
    int32_t id1 = 0;
    int32_t id2 = 0;
    bool created = false;
    bool unlink_now = false;

    CHECK(reg != NULL);
    micros_sysv_registry_init(reg);

    /* Non-existent key without IPC_CREAT -> ENOENT. */
    CHECK(micros_sysv_shmget_core(reg, 1234, 4096, 0600, &cred, &id1, &created)
        == MICROS_POSIX_ENOENT);
    /* Create key 1234. */
    CHECK(micros_sysv_shmget_core(reg, 1234, 4096, MICROS_SYSV_IPC_CREAT | 0600, &cred, &id1, &created)
        == 0 && created && id1 > 0 && reg->active_shm == 1U);
    /* Re-open with IPC_CREAT | IPC_EXCL -> EEXIST. */
    CHECK(micros_sysv_shmget_core(
        reg, 1234, 4096, MICROS_SYSV_IPC_CREAT | MICROS_SYSV_IPC_EXCL | 0600, &cred, &id2, &created
    ) == MICROS_POSIX_EEXIST);
    /* Size larger than existing -> EINVAL; unauthorized user -> EACCES. */
    CHECK(micros_sysv_shmget_core(reg, 1234, 8192, 0600, &cred, &id2, &created)
        == MICROS_POSIX_EINVAL);
    CHECK(micros_sysv_shmget_core(reg, 1234, 4096, 0400, &other, &id2, &created)
        == MICROS_POSIX_EACCES);
    /* Existing lookup returns same id. */
    CHECK(micros_sysv_shmget_core(reg, 1234, 2048, 0600, &cred, &id2, &created)
        == 0 && !created && id2 == id1);

    /* Deferred IPC_RMID while attached: nattch == 1 keeps entry alive until detach! */
    struct micros_sysv_shm_entry *e = micros_sysv_shm_find(reg, id1);

    CHECK(e != NULL);
    e->nattch = 1U;
    CHECK(micros_sysv_shm_mark_rmid(reg, id1, &other, &unlink_now) == MICROS_POSIX_EPERM);
    CHECK(micros_sysv_shm_mark_rmid(reg, id1, &cred, &unlink_now) == 0 && !unlink_now);
    CHECK(reg->active_shm == 1U && micros_sysv_shm_find(reg, id1) != NULL);
    /* Key 1234 is now free to recreate while old id1 is pending detach. */
    CHECK(micros_sysv_shmget_core(reg, 1234, 4096, MICROS_SYSV_IPC_CREAT | 0600, &cred, &id2, &created)
        == 0 && created && id2 != id1 && reg->active_shm == 2U);
    /* Last detach of id1 frees slot and signals immediate unlink. */
    CHECK(micros_sysv_shm_detach_core(reg, id1, &cred, &unlink_now) == 0 && unlink_now);
    CHECK(reg->active_shm == 1U && micros_sysv_shm_find(reg, id1) == NULL);

    /* Immediate IPC_RMID on id2 (nattch == 0). */
    CHECK(micros_sysv_shm_mark_rmid(reg, id2, &cred, &unlink_now) == 0 && unlink_now);
    CHECK(reg->active_shm == 0U);

    /* IPC_PRIVATE always allocates fresh distinct IDs. */
    CHECK(micros_sysv_shmget_core(reg, 0, 4096, 0600, &cred, &id1, &created) == 0 && created);
    CHECK(micros_sysv_shmget_core(reg, 0, 4096, 0600, &cred, &id2, &created) == 0 && created && id2 != id1);
    free(reg);
    return 0;
}

static int test_sem_core(void)
{
    struct micros_sysv_registry *reg = (struct micros_sysv_registry *)calloc(1, sizeof(*reg));
    struct micros_sysv_cred cred = {.euid = 1000, .egid = 1000, .pid = 30, .now_sec = 600};
    int32_t sid = 0;
    int32_t undos[MICROS_SYSV_SEM_SET_MAX];
    struct micros_sysv_semop_block blk;
    bool woke = false;

    CHECK(reg != NULL);
    micros_sysv_registry_init(reg);

    CHECK(micros_sysv_semget_core(reg, 4321, 3, MICROS_SYSV_IPC_CREAT | 0600, &cred, &sid) == 0);
    CHECK(reg->active_sem == 1U);

    /* Atomic multi-op: op0 (+5 on sem 0) + op1 (-1 on sem 1 which is 0) -> EAGAIN & sem 0 UNCHANGED! */
    struct micros_sysv_semop_spec fail_ops[2] = {
        {.sem_num = 0, .sem_op = 5, .sem_flg = MICROS_SYSV_SEM_UNDO},
        {.sem_num = 1, .sem_op = -1, .sem_flg = 0},
    };
    CHECK(micros_sysv_semop_try(reg, sid, fail_ops, 2, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EAGAIN);
    CHECK(blk.sem_num == 1U && !blk.is_zero && !blk.nowait);
    struct micros_sysv_sem_entry *s = micros_sysv_sem_find(reg, sid);

    CHECK(s != NULL && s->elems[0].val == 0 && s->elems[1].val == 0 && !woke);

    /* Regression 1.2a: val==0, [{0,+1,0}, {0,0,IPC_NOWAIT}] -> fails on zero-wait with nowait=true! */
    struct micros_sysv_semop_spec same_sem_zero[2] = {
        {.sem_num = 0, .sem_op = 1, .sem_flg = 0},
        {.sem_num = 0, .sem_op = 0, .sem_flg = MICROS_SYSV_IPC_NOWAIT},
    };
    CHECK(micros_sysv_semop_try(reg, sid, same_sem_zero, 2, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EAGAIN);
    CHECK(blk.sem_num == 0U && blk.is_zero && blk.nowait);

    /* Regression 1.2b: val={0,0}, [{0,+2,0}, {0,-1,IPC_NOWAIT}, {1,-1,0}] -> op1 passes, op2 blocks (!nowait)! */
    struct micros_sysv_semop_spec same_sem_pass_then_block[3] = {
        {.sem_num = 0, .sem_op = 2, .sem_flg = 0},
        {.sem_num = 0, .sem_op = -1, .sem_flg = MICROS_SYSV_IPC_NOWAIT},
        {.sem_num = 1, .sem_op = -1, .sem_flg = 0},
    };
    CHECK(micros_sysv_semop_try(reg, sid, same_sem_pass_then_block, 3, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EAGAIN);
    CHECK(blk.sem_num == 1U && !blk.is_zero && !blk.nowait);

    /* Out-of-range sem_num -> EFBIG; overflow past SEMVMX -> ERANGE. */
    struct micros_sysv_semop_spec bad_num = {.sem_num = 3, .sem_op = 1, .sem_flg = 0};
    CHECK(micros_sysv_semop_try(reg, sid, &bad_num, 1, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EFBIG);

    struct micros_sysv_semop_spec add_ops[2] = {
        {.sem_num = 0, .sem_op = 3, .sem_flg = MICROS_SYSV_SEM_UNDO},
        {.sem_num = 1, .sem_op = 2, .sem_flg = MICROS_SYSV_SEM_UNDO},
    };
    CHECK(micros_sysv_semop_try(reg, sid, add_ops, 2, &cred, NULL, undos, &blk, &woke) == 0 && woke);
    CHECK(s->elems[0].val == 3 && s->elems[1].val == 2);
    CHECK(undos[0] == -3 && undos[1] == -2);

    /* Regression 1.2c: val[0]==3, [{0,-2,0}, {0,-2,IPC_NOWAIT}] -> op1 fails with nowait=true! */
    struct micros_sysv_semop_spec double_dec[2] = {
        {.sem_num = 0, .sem_op = -2, .sem_flg = 0},
        {.sem_num = 0, .sem_op = -2, .sem_flg = MICROS_SYSV_IPC_NOWAIT},
    };
    CHECK(micros_sysv_semop_try(reg, sid, double_dec, 2, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EAGAIN);
    CHECK(blk.sem_num == 0U && !blk.is_zero && blk.nowait && s->elems[0].val == 3);

    /* Regression 1.7: SEM_UNDO overflow past [-SEMVMX, SEMVMX] rejects with ERANGE without mutating! */
    int32_t existing_undo[MICROS_SYSV_SEM_SET_MAX] = {-MICROS_SYSV_SEMVMX, 0};
    struct micros_sysv_semop_spec undo_ovf = {.sem_num = 0, .sem_op = 1, .sem_flg = MICROS_SYSV_SEM_UNDO};
    CHECK(micros_sysv_semop_try(reg, sid, &undo_ovf, 1, &cred, existing_undo, undos, &blk, &woke)
        == MICROS_POSIX_ERANGE);
    CHECK(s->elems[0].val == 3);

    /* Zero-wait on non-zero sem 0 -> EAGAIN; zero-wait on sem 2 (0) -> 0. */
    struct micros_sysv_semop_spec z0 = {.sem_num = 0, .sem_op = 0, .sem_flg = 0};
    struct micros_sysv_semop_spec z2 = {.sem_num = 2, .sem_op = 0, .sem_flg = 0};
    CHECK(micros_sysv_semop_try(reg, sid, &z0, 1, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_EAGAIN);
    CHECK(blk.sem_num == 0U && blk.is_zero && !blk.nowait);
    CHECK(micros_sysv_semop_try(reg, sid, &z2, 1, &cred, NULL, undos, &blk, &woke) == 0);

    /* Overflow check. */
    struct micros_sysv_semop_spec big = {.sem_num = 0, .sem_op = 32766, .sem_flg = 0};
    CHECK(micros_sysv_semop_try(reg, sid, &big, 1, &cred, NULL, undos, &blk, &woke)
        == MICROS_POSIX_ERANGE);

    CHECK(micros_sysv_sem_mark_rmid(reg, sid, &cred) == 0);
    CHECK(reg->active_sem == 0U && micros_sysv_sem_find(reg, sid) == NULL);
    free(reg);
    return 0;
}

static int test_msg_core(void)
{
    struct micros_sysv_registry *reg = (struct micros_sysv_registry *)calloc(1, sizeof(*reg));
    struct micros_sysv_msg_ring *ring = (struct micros_sysv_msg_ring *)calloc(1, sizeof(*ring));
    struct micros_sysv_cred cred = {.euid = 1000, .egid = 1000, .pid = 40, .now_sec = 700};
    int32_t qid = 0;
    bool created = false;
    char buf[64];
    int64_t mtype = 0;
    size_t len = 0;

    CHECK(reg != NULL && ring != NULL);
    micros_sysv_registry_init(reg);
    micros_sysv_msg_ring_init(ring);

    CHECK(micros_sysv_msgget_core(reg, 9001, MICROS_SYSV_IPC_CREAT | 0600, &cred, &qid, &created)
        == 0 && created && reg->active_msg == 1U);

    /* Invalid mtype <= 0 -> EINVAL. */
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 0, "x", 1, &cred) == MICROS_POSIX_EINVAL);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, -5, "x", 1, &cred) == MICROS_POSIX_EINVAL);

    /* Push 4 messages with types 5, 2, 10, 2. */
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 5, "five", 4, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 2, "two-a", 5, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 10, "ten-long", 8, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 2, "two-b", 5, &cred) == 0);

    /* msgtyp = -6 -> must select lowest mtype <= 6, FIFO tie-break -> "two-a" (type 2)! */
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, -6, 0, buf, sizeof(buf), &cred, &mtype, &len) == 0);
    CHECK(mtype == 2 && len == 5 && memcmp(buf, "two-a", 5) == 0);

    /* Exact type 10 with buffer too small (3 bytes) and no MSG_NOERROR -> E2BIG, message stays! */
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 10, 0, buf, 3, &cred, &mtype, &len)
        == MICROS_POSIX_E2BIG);
    /* With MSG_NOERROR -> truncates cleanly to 3 bytes ("ten") and pops message. */
    CHECK(micros_sysv_msgrcv_try(
        reg, ring, qid, 10, MICROS_SYSV_MSG_NOERROR, buf, 3, &cred, &mtype, &len
    ) == 0 && mtype == 10 && len == 3 && memcmp(buf, "ten", 3) == 0);

    /* FIFO msgtyp == 0 -> remaining messages are "five" (5), then "two-b" (2), verifying compaction! */
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 0, 0, buf, sizeof(buf), &cred, &mtype, &len) == 0
        && mtype == 5 && len == 4 && memcmp(buf, "five", 4) == 0);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 0, 0, buf, sizeof(buf), &cred, &mtype, &len) == 0
        && mtype == 2 && len == 5 && memcmp(buf, "two-b", 5) == 0);
    CHECK(ring->used_bytes == 0U && ring->msg_count == 0U);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 0, 0, buf, sizeof(buf), &cred, &mtype, &len)
        == MICROS_POSIX_ENOMSG);

    /* Regression 1.1: mixed 0-byte and non-zero messages must compact without looping! */
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 1, NULL, 0, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 2, "abc", 3, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 3, NULL, 0, &cred) == 0);
    CHECK(micros_sysv_msgsnd_try(reg, ring, qid, 4, "defg", 4, &cred) == 0);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 2, 0, buf, sizeof(buf), &cred, &mtype, &len) == 0
        && mtype == 2 && len == 3 && memcmp(buf, "abc", 3) == 0);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 1, 0, NULL, 0, &cred, &mtype, &len) == 0
        && mtype == 1 && len == 0);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 4, 0, buf, sizeof(buf), &cred, &mtype, &len) == 0
        && mtype == 4 && len == 4 && memcmp(buf, "defg", 4) == 0);
    CHECK(micros_sysv_msgrcv_try(reg, ring, qid, 3, 0, NULL, 0, &cred, &mtype, &len) == 0
        && mtype == 3 && len == 0);
    CHECK(ring->used_bytes == 0U && ring->msg_count == 0U);

    CHECK(micros_sysv_msg_mark_rmid(reg, qid, &cred) == 0);
    CHECK(reg->active_msg == 0U && micros_sysv_msg_find(reg, qid) == NULL);
    free(ring);
    free(reg);
    return 0;
}

int main(void)
{
    if (test_ftok_and_perms() != 0) {
        return 1;
    }
    if (test_shm_core() != 0) {
        return 1;
    }
    if (test_sem_core() != 0) {
        return 1;
    }
    if (test_msg_core() != 0) {
        return 1;
    }
    printf("posix_xsi_test: PASS\n");
    return 0;
}
