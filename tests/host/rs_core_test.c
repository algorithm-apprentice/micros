#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/ds.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/rs.h"
#include "micros/sched.h"
#include "servers/rs/rs_core.h"

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static micros_endpoint_t make_ep(uint16_t slot, uint32_t gen)
{
    return (gen << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

static uint32_t read_u32(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t read_u64(const uint8_t *b)
{
    return (uint64_t)read_u32(b) | ((uint64_t)read_u32(b + 4) << 32);
}

static void write_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void write_u64(uint8_t *b, uint64_t v)
{
    write_u32(b, (uint32_t)v);
    write_u32(b + 4, (uint32_t)(v >> 32));
}

struct mock_ds_entry {
    bool in_use;
    char key[MICROS_DS_KEY_BUFFER_SIZE];
    micros_endpoint_t owner;
    uint64_t value;
};

struct mock_rs_env {
    micros_endpoint_t rs_ep;
    const char *grant_label;
    const struct micros_rs_hw_policy *grant_hw;
    bool fail_grant;
    bool fail_ds_publish_ep;
    bool fail_ds_publish_u64;
    bool fail_sched_start;
    bool fail_hw_apply;
    size_t hw_apply_calls;
    size_t hw_revoke_calls;
    micros_endpoint_t last_hw_apply_ep;
    micros_endpoint_t last_hw_revoke_ep;
    struct micros_rs_hw_policy last_hw_policy;
    size_t ds_publish_ep_calls;
    size_t ds_publish_u64_calls;
    size_t ds_unpublish_calls;
    size_t ds_purge_calls;
    size_t sched_start_calls;
    size_t sched_stop_calls;
    size_t notify_calls;
    micros_endpoint_t last_ds_owner;
    micros_endpoint_t last_ds_value;
    micros_endpoint_t last_purged_owner;
    micros_endpoint_t last_sched_start_ep;
    micros_endpoint_t last_sched_stop_ep;
    micros_endpoint_t last_notified_sub;
    uint64_t last_notified_mask;
    uint64_t last_ds_u64;
    char last_unpublish_key[MICROS_DS_KEY_BUFFER_SIZE];
    struct mock_ds_entry ds[32];
};

static struct mock_ds_entry *mock_ds_find(struct mock_rs_env *env, const char *key, size_t len)
{
    size_t i;

    for (i = 0; i < 32; ++i) {
        if (
            env->ds[i].in_use
            && strlen(env->ds[i].key) == len
            && memcmp(env->ds[i].key, key, len) == 0
        ) {
            return &env->ds[i];
        }
    }
    return NULL;
}

static size_t mock_ds_count(const struct mock_rs_env *env)
{
    size_t count = 0;
    size_t i;

    for (i = 0; i < 32; ++i) {
        if (env->ds[i].in_use) {
            ++count;
        }
    }
    return count;
}

static void mock_ds_put(
    struct mock_rs_env *env,
    const char *key,
    size_t len,
    micros_endpoint_t owner,
    uint64_t value
)
{
    struct mock_ds_entry *slot = mock_ds_find(env, key, len);
    size_t i;

    if (slot == NULL) {
        for (i = 0; i < 32; ++i) {
            if (!env->ds[i].in_use) {
                slot = &env->ds[i];
                break;
            }
        }
    }
    if (slot != NULL && len < sizeof(slot->key)) {
        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        memcpy(slot->key, key, len);
        slot->owner = owner;
        slot->value = value;
    }
}

static bool mock_copy_label(
    void *ctx,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *dst,
    size_t len
)
{
    struct mock_rs_env *env = ctx;

    (void)caller;
    (void)grant;
    if (env->fail_grant) {
        return false;
    }
    if (grant == 2U && env->grant_hw != NULL && len == sizeof(*env->grant_hw)) {
        memcpy(dst, env->grant_hw, len);
        return true;
    }
    if (env->grant_label == NULL || strlen(env->grant_label) < len) {
        return false;
    }
    memcpy(dst, env->grant_label, len);
    return true;
}

static bool mock_hw_apply(
    void *ctx,
    micros_endpoint_t target,
    const struct micros_rs_hw_policy *hw
)
{
    struct mock_rs_env *env = ctx;

    ++env->hw_apply_calls;
    if (env->fail_hw_apply || hw == NULL) {
        return false;
    }
    env->last_hw_apply_ep = target;
    env->last_hw_policy = *hw;
    return true;
}

static void mock_hw_revoke(
    void *ctx,
    micros_endpoint_t target,
    const struct micros_rs_hw_policy *hw
)
{
    struct mock_rs_env *env = ctx;

    (void)hw;
    ++env->hw_revoke_calls;
    env->last_hw_revoke_ep = target;
}

static bool mock_ds_pub_ep(
    void *ctx,
    const char *key,
    size_t key_len,
    micros_endpoint_t owner,
    micros_endpoint_t value,
    bool replace_owner
)
{
    struct mock_rs_env *env = ctx;

    ++env->ds_publish_ep_calls;
    if (!replace_owner || env->fail_ds_publish_ep) {
        return false;
    }
    env->last_ds_owner = owner;
    env->last_ds_value = value;
    mock_ds_put(env, key, key_len, owner, (uint64_t)value);
    return true;
}

static bool mock_ds_pub_u64(
    void *ctx,
    const char *key,
    size_t key_len,
    uint64_t value
)
{
    struct mock_rs_env *env = ctx;

    ++env->ds_publish_u64_calls;
    if (env->fail_ds_publish_u64) {
        return false;
    }
    env->last_ds_u64 = value;
    mock_ds_put(env, key, key_len, env->rs_ep, value);
    return true;
}

static bool mock_ds_unpub(void *ctx, const char *key, size_t key_len)
{
    struct mock_rs_env *env = ctx;
    struct mock_ds_entry *slot = mock_ds_find(env, key, key_len);

    ++env->ds_unpublish_calls;
    memset(env->last_unpublish_key, 0, sizeof(env->last_unpublish_key));
    if (key_len < sizeof(env->last_unpublish_key)) {
        memcpy(env->last_unpublish_key, key, key_len);
    }
    if (slot != NULL) {
        memset(slot, 0, sizeof(*slot));
    }
    return true;
}

static bool mock_ds_purge(void *ctx, micros_endpoint_t owner)
{
    struct mock_rs_env *env = ctx;
    size_t i;

    ++env->ds_purge_calls;
    env->last_purged_owner = owner;
    for (i = 0; i < 32; ++i) {
        if (env->ds[i].in_use && env->ds[i].owner == owner) {
            memset(&env->ds[i], 0, sizeof(env->ds[i]));
        }
    }
    return true;
}

static bool mock_sched_start(
    void *ctx,
    micros_endpoint_t target,
    uint8_t max_p,
    uint8_t init_p,
    uint64_t quantum
)
{
    struct mock_rs_env *env = ctx;

    (void)max_p;
    (void)init_p;
    (void)quantum;
    ++env->sched_start_calls;
    if (env->fail_sched_start) {
        return false;
    }
    env->last_sched_start_ep = target;
    return true;
}

static bool mock_sched_stop(void *ctx, micros_endpoint_t target)
{
    struct mock_rs_env *env = ctx;

    ++env->sched_stop_calls;
    env->last_sched_stop_ep = target;
    return true;
}

static void mock_notify(void *ctx, micros_endpoint_t sub, uint64_t mask)
{
    struct mock_rs_env *env = ctx;

    ++env->notify_calls;
    env->last_notified_sub = sub;
    env->last_notified_mask = mask;
}

static struct micros_rs_backend make_backend(struct mock_rs_env *env)
{
    struct micros_rs_backend backend = {
        .context = env,
        .copy_label_from_caller = mock_copy_label,
        .ds_publish_endpoint = mock_ds_pub_ep,
        .ds_publish_u64 = mock_ds_pub_u64,
        .ds_unpublish = mock_ds_unpub,
        .ds_purge_owner = mock_ds_purge,
        .sched_start = mock_sched_start,
        .sched_stop = mock_sched_stop,
        .notify_dependency = mock_notify,
    };

    return backend;
}

static enum micros_rs_result reply_res(const struct micros_ipc_message *rep)
{
    return (enum micros_rs_result)(int32_t)read_u32(&rep->payload[8]);
}

static struct micros_ipc_message make_up(
    micros_endpoint_t src,
    size_t label_len,
    micros_endpoint_t init_ep,
    uint8_t policy,
    uint8_t max_restarts,
    uint8_t max_p,
    uint8_t init_p,
    uint64_t quantum,
    uint32_t hb_limit
)
{
    struct micros_ipc_message msg;

    memset(&msg, 0, sizeof(msg));
    msg.source = src;
    msg.type = MICROS_RS_MESSAGE_UP;
    write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&msg.payload[8], 1);
    write_u32(&msg.payload[12], (uint32_t)label_len);
    write_u32(&msg.payload[16], init_ep);
    msg.payload[20] = policy;
    msg.payload[21] = max_restarts;
    msg.payload[22] = max_p;
    msg.payload[23] = init_p;
    write_u64(&msg.payload[24], quantum);
    write_u32(&msg.payload[32], hb_limit);
    return msg;
}

static bool test_preserve_and_discard_lifecycle(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    const struct micros_rs_backend backend = {
        .context = &env,
        .copy_label_from_caller = mock_copy_label,
        .ds_publish_endpoint = mock_ds_pub_ep,
        .ds_publish_u64 = mock_ds_pub_u64,
        .ds_unpublish = mock_ds_unpub,
        .ds_purge_owner = mock_ds_purge,
        .sched_start = mock_sched_start,
        .sched_stop = mock_sched_stop,
        .notify_dependency = mock_notify,
    };
    const micros_endpoint_t rs_ep = make_ep(5, 1);
    const micros_endpoint_t admin_ep = make_ep(2, 1);
    const micros_endpoint_t dep_ep = make_ep(6, 1);
    const micros_endpoint_t w1 = make_ep(7, 1);
    const micros_endpoint_t w2 = make_ep(7, 2);
    const micros_endpoint_t e1 = make_ep(8, 1);
    const micros_endpoint_t e2 = make_ep(8, 2);
    struct micros_ipc_message req;
    struct micros_ipc_message rep;

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    /* Subscribe dependency to wildcard "*" */
    env.grant_label = "*";
    memset(&req, 0, sizeof(req));
    req.source = dep_ep;
    req.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 1);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    /* Non-admin cannot issue UP */
    env.grant_label = "worker";
    req = make_up(dep_ep, 6, w1, MICROS_RS_POLICY_PRESERVE, 2, 6, 6, 20000, 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_ACCESS);

    /* Admin issues UP for PRESERVE service "worker" */
    req = make_up(admin_ep, 6, w1, MICROS_RS_POLICY_PRESERVE, 2, 6, 6, 20000, 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_STARTING);
    EXPECT_TRUE(read_u32(&rep.payload[20]) == 1);

    /* Failure-atomic rollback when SCHED start fails during READY */
    env.fail_sched_start = true;
    memset(&req, 0, sizeof(req));
    req.source = w1;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u64(&req.payload[16], 0x1111);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(env.ds_unpublish_calls == 2); /* service.worker + state.worker rolled back */

    /* READY succeeds -> RUNNING, DS published, SCHED started, dep notified UP */
    env.fail_sched_start = false;
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RUNNING);
    EXPECT_TRUE(env.last_ds_value == w1);
    EXPECT_TRUE(env.last_sched_start_ep == w1);
    EXPECT_TRUE(env.last_notified_sub == dep_ep);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_UP);

    /* HEARTBEAT updates checkpoint -> 0x2222 */
    memset(&req, 0, sizeof(req));
    req.source = w1;
    req.type = MICROS_RS_MESSAGE_HEARTBEAT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT);
    write_u32(&req.payload[8], 1);
    write_u64(&req.payload[16], 0x2222);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(env.last_ds_u64 == 0x2222);

    /* Stale CRASH_REPORT rejected */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 6);
    write_u32(&req.payload[16], make_ep(7, 9));
    write_u32(&req.payload[20], w2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_STALE);

    /* Real CRASH_REPORT rotates w1 -> w2 while preserving checkpoint 0x2222 */
    write_u32(&req.payload[16], w1);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RESTARTING);
    EXPECT_TRUE(rep.payload[14] == 1);
    EXPECT_TRUE(read_u32(&rep.payload[16]) == w2);
    EXPECT_TRUE(read_u32(&rep.payload[20]) == 2);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0x2222);
    EXPECT_TRUE(env.last_purged_owner == w1);
    EXPECT_TRUE(env.last_sched_stop_ep == w1);

    /* Old instance w1 READY rejected with NOT_FOUND */
    memset(&req, 0, sizeof(req));
    req.source = w1;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_NOT_FOUND);

    /* Replacement instance w2 READY restores preserved checkpoint 0x2222 & notifies RESTART */
    req.source = w2;
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RUNNING);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0x2222);
    EXPECT_TRUE(env.last_ds_value == w2);
    EXPECT_TRUE(env.last_sched_start_ep == w2);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_RESTART);

    /* DISCARD service "ephemeral" with max_restarts=1 and heartbeat_limit=2 */
    env.grant_label = "ephemeral";
    req = make_up(admin_ep, 9, e1, MICROS_RS_POLICY_DISCARD, 1, 0, 0, 0, 2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.source = e1;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u64(&req.payload[16], 0xdeadbeef);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0xdeadbeef);

    /* HEARTBEAT_TICK(2) trips ephemeral watchdog and explicitly discards state */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_HEARTBEAT_TICK;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u32(&rep.payload[32]) == 1);
    EXPECT_TRUE(strcmp(env.last_unpublish_key, "state.ephemeral") == 0);

    /* Attach replacement e2 after watchdog trip -> checkpoint must be 0 */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_HANG);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 9);
    write_u32(&req.payload[16], e1);
    write_u32(&req.payload[20], e2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0);
    EXPECT_TRUE(read_u32(&rep.payload[20]) == 2);

    /* Second crash exceeds max_restarts=1 -> FAILED + MICROS_RS_EVENT_FAILED */
    write_u32(&req.payload[16], e2);
    write_u32(&req.payload[20], MICROS_ENDPOINT_NONE);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_FAILED);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_FAILED);

    /* Clean DOWN on worker notifies DOWN and clears DS + SCHED */
    env.grant_label = "worker";
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_DOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 6);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_STOPPED);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_DOWN);
    EXPECT_TRUE(st.active_count == 0);
    EXPECT_TRUE(mock_ds_count(&env) == 0);
    return true;
}

static bool test_preserve_failed_purges_state_and_reup_clean(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(7, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t w1 = make_ep(8, 1);
    micros_endpoint_t w2 = make_ep(8, 2);

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    /* Register PRESERVE service with max_restarts=0 */
    env.grant_label = "worker";
    req = make_up(admin_ep, 6, w1, MICROS_RS_POLICY_PRESERVE, 0, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.source = w1;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u64(&req.payload[16], 0x1111);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(mock_ds_find(&env, "state.worker", 12) != NULL);
    EXPECT_TRUE(mock_ds_find(&env, "service.worker", 14) != NULL);

    /* Crash exceeds max_restarts=0 -> FAILED must unpublish BOTH service.worker and state.worker */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 6);
    write_u32(&req.payload[16], w1);
    write_u32(&req.payload[20], MICROS_ENDPOINT_NONE);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_FAILED);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0);
    EXPECT_TRUE(mock_ds_count(&env) == 0);

    /* Re-UP after FAILED with initial_checkpoint=0 -> no stale state in DS, clean DOWN */
    req = make_up(admin_ep, 6, w2, MICROS_RS_POLICY_PRESERVE, 1, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.source = w2;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0);
    EXPECT_TRUE(mock_ds_find(&env, "state.worker", 12) == NULL);

    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_DOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 6);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(mock_ds_count(&env) == 0);
    return true;
}

static bool test_ready_rollback_and_preserve_restart_no_redundant_republish(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(7, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t w1 = make_ep(8, 1);
    micros_endpoint_t w2 = make_ep(8, 2);
    size_t u64_calls_before;

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    env.grant_label = "worker";
    req = make_up(admin_ep, 6, w1, MICROS_RS_POLICY_PRESERVE, 2, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    /* Fail ds_publish_u64 -> rolls back service.worker */
    env.fail_ds_publish_u64 = true;
    memset(&req, 0, sizeof(req));
    req.source = w1;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u64(&req.payload[16], 0x5555);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(mock_ds_count(&env) == 0);
    env.fail_ds_publish_u64 = false;

    /* Fail sched_start on fresh start -> rolls back BOTH service.worker and state.worker */
    env.fail_sched_start = true;
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(mock_ds_count(&env) == 0);
    env.fail_sched_start = false;

    /* Clean READY succeeds */
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(mock_ds_count(&env) == 2);

    /* Crash -> rotate to w2 (state.worker preserved) */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 6);
    write_u32(&req.payload[16], w1);
    write_u32(&req.payload[20], w2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(mock_ds_find(&env, "state.worker", 12) != NULL);

    /* Fail sched_start during PRESERVE restart -> service.worker rolled back, state.worker untouched, no redundant ds_publish_u64 */
    u64_calls_before = env.ds_publish_u64_calls;
    env.fail_sched_start = true;
    memset(&req, 0, sizeof(req));
    req.source = w2;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(env.ds_publish_u64_calls == u64_calls_before);
    EXPECT_TRUE(mock_ds_find(&env, "service.worker", 14) == NULL);
    EXPECT_TRUE(mock_ds_find(&env, "state.worker", 12) != NULL);
    EXPECT_TRUE(mock_ds_find(&env, "state.worker", 12)->value == 0x5555);
    env.fail_sched_start = false;

    /* Retry READY succeeds without redundant ds_publish_u64 */
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(env.ds_publish_u64_calls == u64_calls_before);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 0x5555);
    return true;
}

static bool test_dead_dependency_subscriber_purged_and_densely_packed(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(7, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t persistent_sub = make_ep(6, 1);
    uint32_t gen;

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    /* Persistent subscriber subscribes to "*" */
    env.grant_label = "*";
    memset(&req, 0, sizeof(req));
    req.source = persistent_sub;
    req.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 1);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(st.dependency_count == 1);

    /* Cycle a managed service subscribing & crashing/stopping 80 times (> 64 capacity) */
    for (gen = 1; gen <= 80; ++gen) {
        micros_endpoint_t ep = make_ep(9, gen);

        env.grant_label = "churn";
        req = make_up(admin_ep, 5, ep, MICROS_RS_POLICY_DISCARD, 0, 0, 0, 0, 0);
        micros_rs_handle_request(&st, &backend, &req, &rep);
        EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

        env.grant_label = "*";
        memset(&req, 0, sizeof(req));
        req.source = ep;
        req.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
        write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
        write_u32(&req.payload[8], 1);
        write_u32(&req.payload[12], 1);
        micros_rs_handle_request(&st, &backend, &req, &rep);
        EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
        EXPECT_TRUE(st.dependency_count == 2);

        env.grant_label = "churn";
        memset(&req, 0, sizeof(req));
        req.source = admin_ep;
        if ((gen & 1u) != 0) {
            req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
            write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
            write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 5);
            write_u32(&req.payload[16], ep);
            write_u32(&req.payload[20], MICROS_ENDPOINT_NONE);
        } else {
            req.type = MICROS_RS_MESSAGE_DOWN;
            write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 5);
        }
        micros_rs_handle_request(&st, &backend, &req, &rep);
        EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
        EXPECT_TRUE(st.dependency_count == 1);
        EXPECT_TRUE(st.dependencies[0].in_use);
        EXPECT_TRUE(st.dependencies[0].subscriber == persistent_sub);
        EXPECT_TRUE(!st.dependencies[1].in_use);
    }
    return true;
}

static bool test_rs_shutdown_reverse_dependency_and_auth(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(7, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t blk_ep = make_ep(8, 1);
    micros_endpoint_t mfs_ep = make_ep(9, 1);

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    /* Start blk then mfs, with mfs depending on blk */
    env.grant_label = "blk";
    req = make_up(admin_ep, 3, blk_ep, MICROS_RS_POLICY_DISCARD, 1, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.source = blk_ep;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    env.grant_label = "mfs";
    req = make_up(admin_ep, 3, mfs_ep, MICROS_RS_POLICY_DISCARD, 1, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.source = mfs_ep;
    req.type = MICROS_RS_MESSAGE_READY;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    env.grant_label = "blk";
    memset(&req, 0, sizeof(req));
    req.source = mfs_ep;
    req.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    /* Non-admin SHUTDOWN rejected with ACCESS */
    memset(&req, 0, sizeof(req));
    req.source = blk_ep;
    req.type = MICROS_RS_MESSAGE_SHUTDOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_ACCESS && !st.shutting_down);

    /* Admin SHUTDOWN stops mfs (dependent) before blk, clears DS, and blocks new UP/CRASH_REPORT */
    req.source = admin_ep;
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u32(&rep.payload[32]) == 2);
    EXPECT_TRUE(st.shutting_down && st.active_count == 0 && mock_ds_count(&env) == 0);
    /* Since mfs was stopped before blk, mfs's dep was purged before blk stopped, so mfs never got notified! */
    EXPECT_TRUE(env.last_notified_sub == 0);

    /* Subsequent UP and CRASH_REPORT during shutdown fail closed with STATE */
    env.grant_label = "late";
    req = make_up(admin_ep, 4, make_ep(10, 1), MICROS_RS_POLICY_DISCARD, 0, 6, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_STATE);

    /* Idempotent second SHUTDOWN returns OK with stopped_count = 0 */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_SHUTDOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK && read_u32(&rep.payload[32]) == 0);
    return true;
}

static struct micros_rs_service_info mock_rs_listed[MICROS_RS_SERVICE_CAPACITY];
static size_t mock_rs_listed_bytes;

static bool mock_rs_copy_to_caller(
    void *ctx, micros_endpoint_t caller, micros_grant_t grant, const void *src, size_t len
)
{
    (void)ctx;
    (void)caller;
    (void)grant;
    if (len > sizeof(mock_rs_listed)) {
        return false;
    }
    memcpy(mock_rs_listed, src, len);
    mock_rs_listed_bytes = len;
    return true;
}

static bool test_rs_list_services(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(7, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t blk_ep = make_ep(8, 1);
    micros_endpoint_t mfs_ep = make_ep(9, 1);

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    backend.copy_to_caller = mock_rs_copy_to_caller;
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    env.grant_label = "blk";
    req = make_up(admin_ep, 3, blk_ep, MICROS_RS_POLICY_DISCARD, 1, 5, 6, 20000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    env.grant_label = "mfs";
    req = make_up(admin_ep, 3, mfs_ep, MICROS_RS_POLICY_PRESERVE, 2, 6, 7, 30000, 0);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    mock_rs_listed_bytes = 0;
    memset(mock_rs_listed, 0, sizeof(mock_rs_listed));
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_LIST;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 8 * MICROS_RS_SERVICE_INFO_SIZE);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(read_u32(&rep.payload[32]) == 2);
    EXPECT_TRUE(mock_rs_listed_bytes == 2 * MICROS_RS_SERVICE_INFO_SIZE);
    EXPECT_TRUE(mock_rs_listed[0].endpoint == blk_ep && strcmp(mock_rs_listed[0].label, "blk") == 0);
    EXPECT_TRUE(mock_rs_listed[1].endpoint == mfs_ep && strcmp(mock_rs_listed[1].label, "mfs") == 0);

    /* Unaligned buffer size rejected */
    write_u32(&req.payload[12], 10);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_MALFORMED);
    return true;
}

static bool test_rs_admin_ready_supervision_lifecycle(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t rs_ep = make_ep(11, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t dep_ep = make_ep(6, 1);
    micros_endpoint_t w1 = make_ep(12, 1);
    micros_endpoint_t w2 = make_ep(12, 2);
    micros_endpoint_t w3 = make_ep(12, 3);

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    /* Subscribe dependency to "web" */
    env.grant_label = "web";
    memset(&req, 0, sizeof(req));
    req.source = dep_ep;
    req.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);

    /* Unknown UP flag rejected */
    req = make_up(admin_ep, 3, w1, MICROS_RS_POLICY_DISCARD, 1, 5, 6, 20000, 0);
    write_u32(&req.payload[4], 4U);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_MALFORMED);

    /* Backend failure on ADMIN_READY UP leaves zero leaked state */
    env.fail_sched_start = true;
    write_u32(&req.payload[4], MICROS_RS_UP_FLAG_ADMIN_READY);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(st.service_count == 0 && mock_ds_count(&env) == 0);
    env.fail_sched_start = false;

    /* ADMIN_READY UP transitions directly to RUNNING, publishes DS, starts SCHED, notifies UP */
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RUNNING);
    EXPECT_TRUE(read_u32(&rep.payload[16]) == w1 && read_u32(&rep.payload[20]) == 1);
    EXPECT_TRUE(mock_ds_find(&env, "service.web", 11) != NULL);
    EXPECT_TRUE(mock_ds_find(&env, "service.web", 11)->value == w1);
    EXPECT_TRUE(env.notify_calls == 1 && env.last_notified_mask == MICROS_RS_EVENT_UP);

    /* Two-phase CRASH_REPORT: phase 1 -> RESTARTING (endpoint=0, restart_count=1, instance=2) */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    write_u32(&req.payload[16], w1);
    write_u32(&req.payload[20], MICROS_ENDPOINT_NONE);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RESTARTING);
    EXPECT_TRUE(rep.payload[14] == 1 && read_u32(&rep.payload[20]) == 2);
    EXPECT_TRUE(mock_ds_find(&env, "service.web", 11) == NULL);

    /* Phase 2 with backend failure stays RESTARTING without binding w2 */
    env.fail_sched_start = true;
    write_u32(&req.payload[20], w2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(st.services[0].state == MICROS_RS_STATE_RESTARTING && st.services[0].endpoint == MICROS_ENDPOINT_NONE);
    env.fail_sched_start = false;

    /* Phase 2 succeeds -> RUNNING with w2, rotated DS entry, RESTART notify */
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_RUNNING);
    EXPECT_TRUE(rep.payload[14] == 1 && read_u32(&rep.payload[16]) == w2 && read_u32(&rep.payload[20]) == 2);
    EXPECT_TRUE(mock_ds_find(&env, "service.web", 11) != NULL);
    EXPECT_TRUE(mock_ds_find(&env, "service.web", 11)->value == w2);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_RESTART);

    /* Second crash exceeds max_restarts=1 -> FAILED circuit breaker */
    write_u32(&req.payload[16], w2);
    write_u32(&req.payload[20], w3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == MICROS_RS_STATE_FAILED && rep.payload[14] == 2);
    EXPECT_TRUE(env.last_notified_mask == MICROS_RS_EVENT_FAILED);

    /* DOWN on FAILED cleans slot to STOPPED */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_DOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK && rep.payload[12] == MICROS_RS_STATE_STOPPED);
    return true;
}

static bool test_rs_dynamic_hw_driver_policy(void)
{
    struct micros_rs_state st;
    struct mock_rs_env env;
    struct micros_rs_backend backend;
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    struct micros_rs_hw_policy hw;
    micros_endpoint_t rs_ep = make_ep(11, 1);
    micros_endpoint_t admin_ep = make_ep(3, 1);
    micros_endpoint_t d1 = make_ep(14, 1);
    micros_endpoint_t d2 = make_ep(14, 2);

    memset(&env, 0, sizeof(env));
    env.rs_ep = rs_ep;
    backend = make_backend(&env);
    backend.hw_policy_apply = mock_hw_apply;
    backend.hw_policy_revoke = mock_hw_revoke;
    EXPECT_TRUE(micros_rs_state_initialize(&st, rs_ep, admin_ep));

    memset(&hw, 0, sizeof(hw));
    hw.mmio_base = UINT64_C(0x10004000);
    hw.mmio_length = UINT64_C(0x1000);
    hw.quiesce_offset = UINT32_C(0x70);
    hw.quiesce_value = 0U;
    hw.max_dma_pages = 1U;
    env.grant_label = "rng";
    env.grant_hw = &hw;

    /* Invalid unaligned MMIO base rejected */
    hw.mmio_base = UINT64_C(0x10004004);
    req = make_up(admin_ep, 3, d1, MICROS_RS_POLICY_DISCARD, 2, 0, 0, 0, 0);
    write_u32(&req.payload[4], MICROS_RS_UP_FLAG_ADMIN_READY | MICROS_RS_UP_FLAG_HW_POLICY);
    write_u32(&req.payload[36], 2U);
    write_u32(&req.payload[40], (uint32_t)sizeof(hw));
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_MALFORMED);
    EXPECT_TRUE(env.hw_apply_calls == 0);

    /* Valid UP applies hw policy; DS failure rolls back hw policy atomically */
    hw.mmio_base = UINT64_C(0x10004000);
    env.fail_ds_publish_ep = true;
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_BACKEND);
    EXPECT_TRUE(env.hw_apply_calls == 1 && env.hw_revoke_calls == 1 && env.last_hw_revoke_ep == d1);
    env.fail_ds_publish_ep = false;

    /* Valid UP succeeds -> policy applied to d1 and DS published */
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(env.hw_apply_calls == 2 && env.last_hw_apply_ep == d1);
    EXPECT_TRUE(env.last_hw_policy.mmio_base == UINT64_C(0x10004000) && env.last_hw_policy.max_dma_pages == 1U);

    /* CRASH_REPORT revokes d1 policy and automatically re-applies to d2 */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_RS_CRASH_FAULT);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    write_u32(&req.payload[16], d1);
    write_u32(&req.payload[20], d2);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(env.hw_revoke_calls == 2 && env.last_hw_revoke_ep == d1);
    EXPECT_TRUE(env.hw_apply_calls == 3 && env.last_hw_apply_ep == d2);

    /* DOWN revokes d2 policy cleanly */
    memset(&req, 0, sizeof(req));
    req.source = admin_ep;
    req.type = MICROS_RS_MESSAGE_DOWN;
    write_u32(&req.payload[0], MICROS_RS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 1);
    write_u32(&req.payload[12], 3);
    micros_rs_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(reply_res(&rep) == MICROS_RS_RESULT_OK);
    EXPECT_TRUE(env.hw_revoke_calls == 3 && env.last_hw_revoke_ep == d2);
    return true;
}

int main(void)
{
    if (
        !test_rs_dynamic_hw_driver_policy()
        ||
        !test_preserve_and_discard_lifecycle()
        || !test_preserve_failed_purges_state_and_reup_clean()
        || !test_ready_rollback_and_preserve_restart_no_redundant_republish()
        || !test_dead_dependency_subscriber_purged_and_densely_packed()
        || !test_rs_shutdown_reverse_dependency_and_auth()
        || !test_rs_list_services()
        || !test_rs_admin_ready_supervision_lifecycle()
    ) {
        return 1;
    }
    return 0;
}
