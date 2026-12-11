#include "lib/posix/posix_core.h"
#include "lib/posix/posix_ndbm_core.h"
#include "lib/posix/posix_sysv_core.h"
#include "lib/posix/posix_xsi_ext_core.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static int cmp_ints(const void *a, const void *b)
{
    int x = *(const int *)a;
    int y = *(const int *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

struct twalk_acc {
    int sum;
    int leaves;
};

static void twalk_cb(const void *node, int visit, int depth, void *ctx)
{
    const int *vp = *(const int *const *)node;
    struct twalk_acc *acc = (struct twalk_acc *)ctx;
    (void)depth;
    if (visit == 3) {
        ++acc->leaves;
        acc->sum += *vp;
    } else if (visit == 1) {
        acc->sum += *vp;
    }
}

static int test_ndbm_core(void)
{
    struct micros_ndbm_db db;
    micros_ndbm_init(&db, false);

    CHECK(micros_ndbm_store(&db, (const uint8_t *)"k1", 2U, (const uint8_t *)"val1", 4U, MICROS_NDBM_INSERT) == 0);
    CHECK(micros_ndbm_store(&db, (const uint8_t *)"k1", 2U, (const uint8_t *)"nope", 4U, MICROS_NDBM_INSERT) == 1);
    CHECK(micros_ndbm_store(&db, (const uint8_t *)"k1", 2U, (const uint8_t *)"VAL1!", 5U, MICROS_NDBM_REPLACE) == 0);
    CHECK(micros_ndbm_store(&db, (const uint8_t *)"k2", 2U, (const uint8_t *)"two", 3U, MICROS_NDBM_INSERT) == 0);
    CHECK(micros_ndbm_store(&db, (const uint8_t *)"k3", 2U, (const uint8_t *)"", 0U, MICROS_NDBM_INSERT) == 0);

    size_t vlen = 0U;
    const uint8_t *vp = micros_ndbm_fetch(&db, (const uint8_t *)"k1", 2U, &vlen);
    CHECK(vp != NULL && vlen == 5U && memcmp(vp, "VAL1!", 5U) == 0);
    vp = micros_ndbm_fetch(&db, (const uint8_t *)"k3", 2U, &vlen);
    CHECK(vp != NULL && vlen == 0U);
    CHECK(micros_ndbm_fetch(&db, (const uint8_t *)"missing", 7U, &vlen) == NULL);

    /* Iterate and delete middle entry during traversal */
    size_t klen = 0U;
    int seen = 0;
    for (const uint8_t *k = micros_ndbm_firstkey(&db, &klen); k != NULL; k = micros_ndbm_nextkey(&db, &klen)) {
        ++seen;
        if (klen == 2U && memcmp(k, "k2", 2U) == 0) {
            CHECK(micros_ndbm_delete(&db, k, klen) == 0);
        }
    }
    CHECK(seen == 3 && db.count == 2U);
    CHECK(micros_ndbm_delete(&db, (const uint8_t *)"k2", 2U) == -1);

    /* Serialize & deserialize round-trip */
    uint8_t *dir_b = NULL, *pag_b = NULL;
    size_t dir_l = 0U, pag_l = 0U;
    CHECK(micros_ndbm_serialize(&db, &dir_b, &dir_l, &pag_b, &pag_l) == 0);
    CHECK(dir_l == MICROS_NDBM_DIR_HEADER_SIZE);

    struct micros_ndbm_db db2;
    micros_ndbm_init(&db2, true); /* read-only */
    CHECK(micros_ndbm_deserialize(&db2, dir_b, dir_l, pag_b, pag_l) == 0);
    vp = micros_ndbm_fetch(&db2, (const uint8_t *)"k1", 2U, &vlen);
    CHECK(vp != NULL && vlen == 5U && memcmp(vp, "VAL1!", 5U) == 0);
    CHECK(micros_ndbm_store(&db2, (const uint8_t *)"x", 1U, (const uint8_t *)"y", 1U, MICROS_NDBM_INSERT) == -1);
    CHECK(db2.err_flag != 0);

    /* Corrupt checksum / bad magic / truncated pag must be rejected cleanly */
    struct micros_ndbm_db bad;
    micros_ndbm_init(&bad, false);
    pag_b[0] ^= 0xffU;
    CHECK(micros_ndbm_deserialize(&bad, dir_b, dir_l, pag_b, pag_l) == -1 && bad.count == 0U);
    pag_b[0] ^= 0xffU;
    dir_b[0] = 'X';
    CHECK(micros_ndbm_deserialize(&bad, dir_b, dir_l, pag_b, pag_l) == -1 && bad.count == 0U);
    micros_ndbm_destroy(&bad);

    /* Finding 6: oversized record exceeding cumulative 16 MiB must fail BEFORE mutating db! */
    size_t before_cnt = db.count;
    size_t before_bytes = db.total_pag_bytes;
    CHECK(micros_ndbm_store(&db, (const uint8_t *)"big", 3U, (const uint8_t *)"v",
        MICROS_NDBM_MAX_BYTES, MICROS_NDBM_INSERT) == -1);
    CHECK(db.count == before_cnt && db.total_pag_bytes == before_bytes
        && micros_ndbm_fetch(&db, (const uint8_t *)"big", 3U, &vlen) == NULL);

    free(dir_b);
    free(pag_b);
    micros_ndbm_destroy(&db2);
    micros_ndbm_destroy(&db);
    return 0;
}

static int test_xsi_prng_crypt_libgen_search_fmtmsg_time_bessel(void)
{
    /* 1. *rand48 deterministic POSIX constants */
    struct micros_rand48_state r48;
    micros_rand48_init(&r48);
    unsigned short x1[3] = {0x330eU, 0x002aU, 0x0000U};
    unsigned short x2[3] = {0x330eU, 0x002aU, 0x0000U};
    double d1 = micros_erand48_core(&r48, x1);
    double d2 = micros_erand48_core(&r48, x2);
    CHECK(d1 >= 0.0 && d1 < 1.0 && d1 == d2);
    long n1 = micros_nrand48_core(&r48, x1);
    CHECK(n1 >= 0L);
    long j1v = micros_jrand48_core(&r48, x1);
    CHECK(j1v >= -2147483648L && j1v <= 2147483647L);
    micros_srand48_core(&r48, 42L);
    unsigned short *prev = micros_seed48_core(&r48, x1);
    CHECK(prev[0] == 0x330eU && prev[1] == 42U && prev[2] == 0U);
    unsigned short lc[7] = {1U, 2U, 3U, 0xe66dU, 0xdeecU, 0x0005U, 0x000bU};
    micros_lcong48_core(&r48, lc);
    CHECK(r48.x[0] == 1U && r48.x[1] == 2U && r48.x[2] == 3U);

    /* 2. random/srandom/initstate/setstate (including cold initstate -> setstate restore!) */
    struct micros_random_state rs;
    memset(&rs, 0, sizeof(rs));
    char st_a[64], st_b[128], st_small[8];
    CHECK(micros_initstate_core(&rs, 123U, st_a, 4U) == NULL);
    /* Cold initstate must initialize default_buf as Type-3 (deg=31) before returning it! */
    char *cold_old = micros_initstate_core(&rs, 123U, st_small, sizeof(st_small));
    CHECK(cold_old == (char *)rs.default_buf);
    CHECK(micros_random_core(&rs) >= 0L);
    CHECK(micros_setstate_core(&rs, cold_old) == st_small && rs.deg == 31 && rs.sep == 3);
    /* Invalid fptr/rptr header must be rejected by setstate! */
    char bad_st[16];
    memset(bad_st, 0, sizeof(bad_st));
    bad_st[0] = 5; /* rptr=5 with deg=0 */
    CHECK(micros_setstate_core(&rs, bad_st) == NULL);
    CHECK(micros_initstate_core(&rs, 999U, st_a, sizeof(st_a)) != NULL);
    long ra1 = micros_random_core(&rs);
    char *old_a = micros_initstate_core(&rs, 555U, st_b, sizeof(st_b));
    CHECK(old_a == st_a);
    long rb1 = micros_random_core(&rs);
    CHECK(ra1 >= 0L && rb1 >= 0L);
    CHECK(micros_setstate_core(&rs, st_a) == st_b);
    micros_srandom_core(&rs, 999U);
    CHECK(micros_random_core(&rs) == ra1);

    /* 3. a64l / l64a */
    char rbuf[8];
    CHECK(strcmp(micros_l64a_core(0L, rbuf), "") == 0);
    CHECK(micros_a64l_core("") == 0L);
    const char *enc = micros_l64a_core(123456789L, rbuf);
    CHECK(enc[0] != '\0' && micros_a64l_core(enc) == 123456789L);
    CHECK(micros_a64l_core("zzzzz1") < 0L); /* 32-bit sign extension */

    /* 4. crypt (2-char traditional salt + $5$ SHA-256 salt + validation) */
    char h1[80], h2[80], h3[80];
    CHECK(micros_crypt_core("secret", "ab", h1, sizeof(h1)) == 0);
    CHECK(micros_crypt_core("secret", "ab", h2, sizeof(h2)) == 0);
    CHECK(micros_crypt_core("secret", "cd", h3, sizeof(h3)) == 0);
    CHECK(strlen(h1) == 13U && h1[0] == 'a' && h1[1] == 'b');
    CHECK(strcmp(h1, h2) == 0 && strcmp(h1, h3) != 0);
    CHECK(micros_crypt_core("secret", "$5$micros$", h1, sizeof(h1)) == 0);
    CHECK(strncmp(h1, "$5$micros$", 10U) == 0 && strlen(h1) == 53U);
    CHECK(micros_crypt_core("secret", "!!", h1, sizeof(h1)) == -1);
    CHECK(micros_crypt_core("secret", "$5$$", h1, sizeof(h1)) == -1);

    /* 5. basename / dirname */
    char p1[] = "/usr/lib///";
    CHECK(strcmp(micros_basename_core(p1), "lib") == 0);
    char p2[] = "/usr/lib///";
    CHECK(strcmp(micros_dirname_core(p2), "/usr") == 0);
    char p3[] = "///";
    CHECK(strcmp(micros_basename_core(p3), "/") == 0);
    char p4[] = "///";
    CHECK(strcmp(micros_dirname_core(p4), "/") == 0);
    char p5[] = "plain";
    CHECK(strcmp(micros_dirname_core(p5), ".") == 0);
    CHECK(strcmp(micros_basename_core(NULL), ".") == 0);
    CHECK(strcmp(micros_dirname_core(NULL), ".") == 0);

    /* 6. <search.h>: hsearch, tsearch/twalk/tdelete, lsearch/lfind, insque/remque */
    struct micros_hsearch_table ht = {0};
    CHECK(micros_hcreate_core(&ht, 16U) != 0);
    int v1 = 11, v2 = 22;
    struct micros_hsearch_entry *he = micros_hsearch_core(&ht, (struct micros_hsearch_entry){"alpha", &v1}, true);
    CHECK(he != NULL && he->data == &v1);
    CHECK(micros_hsearch_core(&ht, (struct micros_hsearch_entry){"beta", &v2}, true) != NULL);
    he = micros_hsearch_core(&ht, (struct micros_hsearch_entry){"alpha", NULL}, false);
    CHECK(he != NULL && *(int *)he->data == 11);
    CHECK(micros_hsearch_core(&ht, (struct micros_hsearch_entry){"missing", NULL}, false) == NULL);
    micros_hdestroy_core(&ht);

    void *root = NULL;
    int vals[5] = {30, 10, 50, 20, 40};
    for (int i = 0; i < 5; ++i) {
        void *n = micros_tsearch_core(&vals[i], &root, cmp_ints);
        CHECK(n != NULL && *(int **)n == &vals[i]);
    }
    CHECK(micros_tfind_core(&vals[3], &root, cmp_ints) != NULL);
    struct twalk_acc acc = {0, 0};
    micros_twalk_core(root, twalk_cb, &acc);
    CHECK(acc.sum == 150 && acc.leaves == 2);
    for (int i = 0; i < 5; ++i) {
        CHECK(micros_tdelete_core(&vals[i], &root, cmp_ints) != NULL);
    }
    CHECK(root == NULL);

    int arr[8] = {5, 10, 15};
    size_t nel = 3U;
    int key_ok = 10, key_new = 20;
    CHECK(micros_lfind_core(&key_ok, arr, &nel, sizeof(int), cmp_ints) == &arr[1]);
    CHECK(micros_lfind_core(&key_new, arr, &nel, sizeof(int), cmp_ints) == NULL);
    CHECK(micros_lsearch_core(&key_new, arr, &nel, sizeof(int), cmp_ints) == &arr[3]);
    CHECK(nel == 4U && arr[3] == 20);

    struct qn { struct qn *f, *b; int id; } q1 = {0, 0, 1}, q2 = {0, 0, 2}, q3 = {0, 0, 3};
    micros_insque_core(&q1, NULL);
    micros_insque_core(&q2, &q1);
    micros_insque_core(&q3, &q1);
    CHECK(q1.f == &q3 && q3.f == &q2 && q2.b == &q3 && q3.b == &q1);
    micros_remque_core(&q3);
    CHECK(q1.f == &q2 && q2.b == &q1);

    /* 7. fmtmsg_format (MSGVERB + SEV_LEVEL) */
    char fbuf[256];
    CHECK(micros_fmtmsg_format("UX:app", 2, "disk full", "free space", "UX:app:001",
        NULL, NULL, fbuf, sizeof(fbuf)) == 0);
    CHECK(strstr(fbuf, "UX:app: ERROR: disk full\nTO FIX: free space  UX:app:001\n") != NULL);
    CHECK(micros_fmtmsg_format("UX:app", 5, "custom msg", "act", "tag",
        "severity:text", "CRIT,5,CRITICAL", fbuf, sizeof(fbuf)) == 0);
    CHECK(strcmp(fbuf, "CRITICAL: custom msg\n") == 0);
    /* Finding 4: trailing ':' in MSGVERB falls back to all components; invalid severity fails! */
    CHECK(micros_fmtmsg_format("UX:app", 2, "msg", "fix", "tag",
        "label:", NULL, fbuf, sizeof(fbuf)) == 0);
    CHECK(strstr(fbuf, "UX:app: ERROR: msg\nTO FIX: fix  tag\n") != NULL);
    CHECK(micros_fmtmsg_format("UX:app", -1, "msg", NULL, NULL, NULL, NULL, fbuf, sizeof(fbuf)) == -1);
    CHECK(micros_fmtmsg_format("UX:app", 99, "msg", NULL, NULL, NULL, NULL, fbuf, sizeof(fbuf)) == -1);

    /* 8. strptime (including Finding 5: standalone %C, %y before %C, and %H + %p!) */
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    char *ep = micros_strptime_core("Fri Dec 11 2026 02:35:45 PM", "%a %b %d %Y %r", &tm);
    CHECK(ep != NULL && *ep == '\0');
    CHECK(tm.tm_wday == 5 && tm.tm_mon == 11 && tm.tm_mday == 11 && tm.tm_year == 126
        && tm.tm_hour == 14 && tm.tm_min == 35 && tm.tm_sec == 45);
    memset(&tm, 0, sizeof(tm));
    CHECK(micros_strptime_core("20", "%C", &tm) != NULL && tm.tm_year == 100);
    memset(&tm, 0, sizeof(tm));
    CHECK(micros_strptime_core("95 20", "%y %C", &tm) != NULL && tm.tm_year == 195);
    memset(&tm, 0, sizeof(tm));
    CHECK(micros_strptime_core("09 PM", "%H %p", &tm) != NULL && tm.tm_hour == 9);
    CHECK(micros_strptime_core("bad", "%Y-%m-%d", &tm) == NULL);

    /* 9. Bessel functions compared directly against host libm + Finding 1 edge regressions! */
    const double xs[] = {0.5, 2.5, 8.0, 15.0, 25.0};
    for (size_t i = 0U; i < sizeof(xs) / sizeof(xs[0]); ++i) {
        double x = xs[i];
        CHECK(fabs(micros_j0_core(x) - j0(x)) < 1e-11);
        CHECK(fabs(micros_j1_core(x) - j1(x)) < 1e-11);
        CHECK(fabs(micros_jn_core(3, x) - jn(3, x)) < 1e-11);
        CHECK(fabs(micros_jn_core(-3, x) - jn(-3, x)) < 1e-11);
        CHECK(fabs(micros_y0_core(x) - y0(x)) < 1e-11);
        CHECK(fabs(micros_y1_core(x) - y1(x)) < 1e-11);
        CHECK(fabs(micros_yn_core(3, x) - yn(3, x)) < 1e-11);
    }
    /* Finding 1: INT_MIN / INT_MAX (zero UB, fast O(1) for jn) and tiny x (no NaN!). */
    CHECK(micros_jn_core(INT_MIN, 1.0) == 0.0);
    CHECK(micros_jn_core(INT_MAX, 1.0) == 0.0);
    CHECK(isinf(micros_yn_core(INT_MIN, 1.0)) && micros_yn_core(INT_MIN, 1.0) < 0.0);
    CHECK(isinf(micros_yn_core(INT_MAX, 1.0)) && micros_yn_core(INT_MAX, 1.0) < 0.0);
    CHECK(fabs(micros_jn_core(2, 1e-105) - 1.25e-211) < 1e-224);
    CHECK(fabs(micros_jn_core(2, 1e-150) - 1.25e-301) < 1e-314);
    CHECK(!isnan(micros_jn_core(2, 1e-200)) && micros_jn_core(2, 1e-200) == 0.0);
    CHECK(isinf(micros_y0_core(0.0)) && micros_y0_core(0.0) < 0.0);
    CHECK(isnan(micros_y0_core(-1.0)));

    /* 10. swab / ffsl / ffsll */
    char sw_in[5] = "ABCD!";
    char sw_out[5] = {0};
    micros_swab_core(sw_in, sw_out, 5);
    CHECK(memcmp(sw_out, "BADC", 4U) == 0);
    CHECK(micros_ffsl_core(0L) == 0 && micros_ffsl_core(1L) == 1 && micros_ffsl_core(0x80L) == 8);
    CHECK(micros_ffsll_core(0LL) == 0 && micros_ffsll_core(1LL << 40) == 41);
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
    if (test_ndbm_core() != 0) {
        return 1;
    }
    if (test_xsi_prng_crypt_libgen_search_fmtmsg_time_bessel() != 0) {
        return 1;
    }
    printf("posix_xsi_test: PASS\n");
    return 0;
}
