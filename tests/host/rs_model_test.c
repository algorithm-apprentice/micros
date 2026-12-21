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

#define MODEL_STEPS 16384
#define LABEL_POOL 10
#define MODEL_DS_CAPACITY 64

static const char *const k_labels[LABEL_POOL] = {
    "svc0", "svc1", "svc2", "svc3", "svc4",
    "svc5", "svc6", "svc7", "svc8", "svc9",
};

struct ref_service {
    bool exists;
    uint8_t state;
    uint8_t policy;
    uint8_t max_restarts;
    uint8_t restart_count;
    uint8_t sched_max;
    uint8_t heartbeat_limit;
    uint8_t missed;
    bool has_checkpoint;
    bool update_transferred;
    uint16_t update_count;
    uint64_t checkpoint;
    uint32_t instance_id;
    endpoint_t endpoint;
    endpoint_t update_endpoint;
    endpoint_t last_crashed;
};

struct model_ds_entry {
    bool in_use;
    char key[DS_KEY_BUFFER_SIZE];
    endpoint_t owner;
    uint64_t value;
};

struct model_ctx {
    const char *grant_label;
    uint8_t fail_mode; /* 0=none, 1=ds_pub_ep, 2=ds_pub_u64, 3=sched_start */
    endpoint_t rs_ep;
    struct model_ds_entry ds[MODEL_DS_CAPACITY];
    endpoint_t sched_ep[PROCESS_CAPACITY];
};

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static endpoint_t make_ep(uint16_t slot, uint32_t gen)
{
    return (gen << ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

static uint32_t read_u32(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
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

static uint64_t read_u64(const uint8_t *b)
{
    return (uint64_t)read_u32(b) | ((uint64_t)read_u32(b + 4) << 32);
}

static struct model_ds_entry *model_ds_find(
    struct model_ctx *m,
    const char *key,
    size_t len
)
{
    size_t i;

    for (i = 0; i < MODEL_DS_CAPACITY; ++i) {
        if (
            m->ds[i].in_use
            && strlen(m->ds[i].key) == len
            && memcmp(m->ds[i].key, key, len) == 0
        ) {
            return &m->ds[i];
        }
    }
    return NULL;
}

static void model_ds_put(
    struct model_ctx *m,
    const char *key,
    size_t len,
    endpoint_t owner,
    uint64_t value
)
{
    struct model_ds_entry *slot = model_ds_find(m, key, len);
    size_t i;

    if (slot == NULL) {
        for (i = 0; i < MODEL_DS_CAPACITY; ++i) {
            if (!m->ds[i].in_use) {
                slot = &m->ds[i];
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

static bool m_copy_label(
    void *ctx,
    endpoint_t caller,
    grant_t grant,
    uint8_t *dst,
    size_t len
)
{
    struct model_ctx *m = ctx;

    (void)caller;
    (void)grant;
    memcpy(dst, m->grant_label, len);
    return true;
}

static bool m_ds_pub_ep(
    void *ctx,
    const char *k,
    size_t kl,
    endpoint_t owner,
    endpoint_t val,
    bool rep
)
{
    struct model_ctx *m = ctx;

    if (!rep || m->fail_mode == 1) {
        return false;
    }
    model_ds_put(m, k, kl, owner, (uint64_t)val);
    return true;
}

static bool m_ds_pub_u64(void *ctx, const char *k, size_t kl, uint64_t v)
{
    struct model_ctx *m = ctx;

    if (m->fail_mode == 2) {
        return false;
    }
    model_ds_put(m, k, kl, m->rs_ep, v);
    return true;
}

static bool m_ds_unpub(void *ctx, const char *k, size_t kl)
{
    struct model_ctx *m = ctx;
    struct model_ds_entry *slot = model_ds_find(m, k, kl);

    if (slot != NULL) {
        memset(slot, 0, sizeof(*slot));
    }
    return true;
}

static bool m_ds_purge(void *ctx, endpoint_t owner)
{
    struct model_ctx *m = ctx;
    size_t i;

    for (i = 0; i < MODEL_DS_CAPACITY; ++i) {
        if (m->ds[i].in_use && m->ds[i].owner == owner) {
            memset(&m->ds[i], 0, sizeof(m->ds[i]));
        }
    }
    return true;
}

static bool m_sched_start(
    void *ctx,
    endpoint_t t,
    uint8_t mp,
    uint8_t ip,
    uint64_t q
)
{
    struct model_ctx *m = ctx;
    uint16_t slot = (uint16_t)(t & ((1u << ENDPOINT_SLOT_BITS) - 1u));

    (void)mp;
    (void)ip;
    (void)q;
    if (m->fail_mode == 3) {
        return false;
    }
    if (slot < PROCESS_CAPACITY) {
        m->sched_ep[slot] = t;
    }
    return true;
}

static bool m_sched_stop(void *ctx, endpoint_t t)
{
    struct model_ctx *m = ctx;
    uint16_t slot = (uint16_t)(t & ((1u << ENDPOINT_SLOT_BITS) - 1u));

    if (slot < PROCESS_CAPACITY && m->sched_ep[slot] == t) {
        m->sched_ep[slot] = ENDPOINT_NONE;
    }
    return true;
}

static void m_notify(void *ctx, endpoint_t s, uint64_t mask)
{
    (void)ctx;
    (void)s;
    (void)mask;
}

static bool check_invariants(
    const struct rs_state *sut,
    struct model_ctx *ctx,
    const struct ref_service ref[LABEL_POOL],
    uint64_t seed,
    size_t step
)
{
    size_t active_expected = 0;
    size_t i;

    /* 1. Active list bijection */
    for (i = 0; i < sut->active_count; ++i) {
        uint16_t idx = sut->active_services[i];

        if (
            idx >= RS_SERVICE_CAPACITY
            || !sut->services[idx].in_use
            || !sut->services[idx].in_active_list
            || sut->services[idx].active_pos != i
        ) {
            fprintf(
                stderr,
                "seed=%llu step=%zu broken active_services at %zu\n",
                (unsigned long long)seed,
                step,
                i
            );
            return false;
        }
    }

    /* 2. Endpoint reverse-index bijection across all 64 slots */
    for (i = 0; i < PROCESS_CAPACITY; ++i) {
        int16_t mapped = sut->endpoint_index[i];

        if (mapped >= 0) {
            uint16_t ep_slot;

            if (
                mapped >= RS_SERVICE_CAPACITY
                || !sut->services[mapped].in_use
                || sut->services[mapped].endpoint == ENDPOINT_NONE
            ) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu dangling endpoint_index[%zu]=%d\n",
                    (unsigned long long)seed,
                    step,
                    i,
                    (int)mapped
                );
                return false;
            }
            ep_slot = (uint16_t)(
                sut->services[mapped].endpoint
                & ((1u << ENDPOINT_SLOT_BITS) - 1u)
            );
            if (ep_slot != i) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu mismatched endpoint_index[%zu]\n",
                    (unsigned long long)seed,
                    step,
                    i
                );
                return false;
            }
        }
    }

    /* 3. Dense dependency packing invariant + zero dead managed subscribers */
    for (i = 0; i < RS_DEPENDENCY_CAPACITY; ++i) {
        bool expected_used = (i < sut->dependency_count);

        if (sut->dependencies[i].in_use != expected_used) {
            fprintf(
                stderr,
                "seed=%llu step=%zu non-dense dependency slot %zu (count=%u)\n",
                (unsigned long long)seed,
                step,
                i,
                (unsigned)sut->dependency_count
            );
            return false;
        }
        if (expected_used) {
            endpoint_t sub = sut->dependencies[i].subscriber;
            uint16_t sub_slot = (uint16_t)(sub & ((1u << ENDPOINT_SLOT_BITS) - 1u));

            if (sub_slot >= 10 && sub_slot < 10 + 2 * LABEL_POOL) {
                size_t svc_i = (size_t)((sub_slot - 10) % LABEL_POOL);

                if (!ref[svc_i].exists || ref[svc_i].endpoint != sub) {
                    fprintf(
                        stderr,
                        "seed=%llu step=%zu leaked dead subscriber 0x%x\n",
                        (unsigned long long)seed,
                        step,
                        (unsigned)sub
                    );
                    return false;
                }
            }
        }
    }

    /* 4. Per-service state + DS key consistency + SCHED consistency */
    for (i = 0; i < LABEL_POOL; ++i) {
        const struct rs_service *found = NULL;
        char svc_key[32];
        char state_key[32];
        struct model_ds_entry *ds_svc;
        struct model_ds_entry *ds_state;
        uint16_t proc_slot_a = (uint16_t)(10 + i);
        uint16_t proc_slot_b = (uint16_t)(10 + LABEL_POOL + i);
        size_t j;

        for (j = 0; j < RS_SERVICE_CAPACITY; ++j) {
            if (
                sut->services[j].in_use
                && strcmp(sut->services[j].label, k_labels[i]) == 0
            ) {
                found = &sut->services[j];
                break;
            }
        }
        if (ref[i].exists != (found != NULL)) {
            fprintf(
                stderr,
                "seed=%llu step=%zu label=%s existence mismatch\n",
                (unsigned long long)seed,
                step,
                k_labels[i]
            );
            return false;
        }
        if (found == NULL) {
            continue;
        }
        if (
            ref[i].state == RS_STATE_STARTING
            || ref[i].state == RS_STATE_RUNNING
            || ref[i].state == RS_STATE_RESTARTING
            || ref[i].state == RS_STATE_UPDATING
        ) {
            ++active_expected;
        }
        if (
            found->state != ref[i].state
            || found->state_policy != ref[i].policy
            || found->restart_count != ref[i].restart_count
            || found->update_count != ref[i].update_count
            || found->missed_heartbeats != ref[i].missed
            || found->instance_id != ref[i].instance_id
            || found->endpoint != ref[i].endpoint
            || found->update_endpoint != ref[i].update_endpoint
            || found->checkpoint != ref[i].checkpoint
            || found->has_checkpoint != ref[i].has_checkpoint
        ) {
            fprintf(
                stderr,
                "seed=%llu step=%zu label=%s state mismatch sut=(%u,rc=%u,uc=%u,hb=%u,id=%u,ep=0x%x,uep=0x%x,cp=%llu,hc=%u) ref=(%u,rc=%u,uc=%u,hb=%u,id=%u,ep=0x%x,uep=0x%x,cp=%llu,hc=%u)\n",
                (unsigned long long)seed,
                step,
                k_labels[i],
                (unsigned)found->state,
                (unsigned)found->restart_count,
                (unsigned)found->update_count,
                (unsigned)found->missed_heartbeats,
                (unsigned)found->instance_id,
                (unsigned)found->endpoint,
                (unsigned)found->update_endpoint,
                (unsigned long long)found->checkpoint,
                (unsigned)found->has_checkpoint,
                (unsigned)ref[i].state,
                (unsigned)ref[i].restart_count,
                (unsigned)ref[i].update_count,
                (unsigned)ref[i].missed,
                (unsigned)ref[i].instance_id,
                (unsigned)ref[i].endpoint,
                (unsigned)ref[i].update_endpoint,
                (unsigned long long)ref[i].checkpoint,
                (unsigned)ref[i].has_checkpoint
            );
            return false;
        }

        snprintf(svc_key, sizeof(svc_key), "service.%s", k_labels[i]);
        snprintf(state_key, sizeof(state_key), "state.%s", k_labels[i]);
        ds_svc = model_ds_find(ctx, svc_key, strlen(svc_key));
        ds_state = model_ds_find(ctx, state_key, strlen(state_key));

        if (ref[i].state == RS_STATE_RUNNING || ref[i].state == RS_STATE_UPDATING) {
            uint16_t live_slot = (uint16_t)(
                ref[i].endpoint & ((1u << ENDPOINT_SLOT_BITS) - 1u)
            );
            uint16_t other_slot = live_slot == proc_slot_a ? proc_slot_b : proc_slot_a;

            if (
                ds_svc == NULL
                || (endpoint_t)ds_svc->value != ref[i].endpoint
                || ds_svc->owner != ref[i].endpoint
            ) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu label=%s missing/wrong DS service entry\n",
                    (unsigned long long)seed,
                    step,
                    k_labels[i]
                );
                return false;
            }
            if (ctx->sched_ep[live_slot] != ref[i].endpoint || ctx->sched_ep[other_slot] != ENDPOINT_NONE) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu label=%s missing/wrong SCHED entry\n",
                    (unsigned long long)seed,
                    step,
                    k_labels[i]
                );
                return false;
            }
        } else {
            if (ds_svc != NULL) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu label=%s leaked DS service entry in state %u\n",
                    (unsigned long long)seed,
                    step,
                    k_labels[i],
                    (unsigned)ref[i].state
                );
                return false;
            }
            if (
                ctx->sched_ep[proc_slot_a] != ENDPOINT_NONE
                || ctx->sched_ep[proc_slot_b] != ENDPOINT_NONE
            ) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu label=%s leaked SCHED entry in state %u\n",
                    (unsigned long long)seed,
                    step,
                    k_labels[i],
                    (unsigned)ref[i].state
                );
                return false;
            }
        }

        if (ref[i].has_checkpoint) {
            if (ds_state == NULL || ds_state->value != ref[i].checkpoint) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu label=%s missing/wrong DS state entry\n",
                    (unsigned long long)seed,
                    step,
                    k_labels[i]
                );
                return false;
            }
        } else if (ds_state != NULL) {
            fprintf(
                stderr,
                "seed=%llu step=%zu label=%s leaked DS state entry\n",
                (unsigned long long)seed,
                step,
                k_labels[i]
            );
            return false;
        }
    }
    if (sut->active_count != active_expected) {
        fprintf(
            stderr,
            "seed=%llu step=%zu active_count mismatch sut=%u ref=%zu\n",
            (unsigned long long)seed,
            step,
            (unsigned)sut->active_count,
            active_expected
        );
        return false;
    }
    return true;
}

int main(void)
{
    const uint64_t seed = UINT64_C(0x52534d4f44454c01);
    uint64_t rng = seed;
    struct rs_state sut;
    struct model_ctx ctx;
    struct ref_service ref[LABEL_POOL];
    uint32_t next_gen[LABEL_POOL];
    const struct rs_backend backend = {
        .context = &ctx,
        .copy_label_from_caller = m_copy_label,
        .ds_publish_endpoint = m_ds_pub_ep,
        .ds_publish_u64 = m_ds_pub_u64,
        .ds_unpublish = m_ds_unpub,
        .ds_purge_owner = m_ds_purge,
        .sched_start = m_sched_start,
        .sched_stop = m_sched_stop,
        .notify_dependency = m_notify,
    };
    const endpoint_t self_ep = make_ep(1, 1);
    const endpoint_t admin_ep = make_ep(2, 1);
    const endpoint_t dep_ep = make_ep(3, 1);
    size_t step;
    size_t i;

    memset(&ctx, 0, sizeof(ctx));
    ctx.rs_ep = self_ep;
    for (i = 0; i < PROCESS_CAPACITY; ++i) {
        ctx.sched_ep[i] = ENDPOINT_NONE;
    }
    memset(ref, 0, sizeof(ref));
    for (i = 0; i < LABEL_POOL; ++i) {
        ref[i].endpoint = ENDPOINT_NONE;
        ref[i].update_endpoint = ENDPOINT_NONE;
        ref[i].last_crashed = ENDPOINT_NONE;
        next_gen[i] = 1;
    }
    if (!rs_state_initialize(&sut, self_ep, admin_ep)) {
        return 1;
    }

    for (step = 0; step < MODEL_STEPS; ++step) {
        uint64_t op = rng_next(&rng) % 12;
        size_t idx = (size_t)(rng_next(&rng) % LABEL_POOL);
        uint16_t slot = (uint16_t)(10 + idx);
        uint16_t alt_slot = (uint16_t)(10 + LABEL_POOL + idx);
        uint64_t fault_roll = rng_next(&rng) % 16;
        struct ipc_message req;
        struct ipc_message rep;
        int32_t actual_res;

        ctx.grant_label = k_labels[idx];
        ctx.fail_mode = (fault_roll >= 1 && fault_roll <= 3) ? (uint8_t)fault_roll : 0;
        memset(&req, 0, sizeof(req));
        write_u32(&req.payload[0], RS_PROTOCOL_VERSION);

        if (op == 0) {
            /* UP */
            endpoint_t ep = make_ep(slot, next_gen[idx]);
            uint8_t pol = (uint8_t)(rng_next(&rng) % 2);
            uint8_t mr = (uint8_t)(rng_next(&rng) % 4);
            uint8_t hb = (uint8_t)(rng_next(&rng) % 5);
            bool auth = (rng_next(&rng) % 6) != 0;
            int32_t exp_res;

            req.source = auth ? admin_ep : dep_ep;
            req.type = RS_MESSAGE_UP;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], ep);
            req.payload[20] = pol;
            req.payload[21] = mr;
            req.payload[22] = 6;
            req.payload[23] = 6;
            write_u64(&req.payload[24], 20000);
            write_u32(&req.payload[32], hb);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!auth) {
                exp_res = RS_RESULT_ACCESS;
            } else if (
                ref[idx].exists
                && ref[idx].state != RS_STATE_STOPPED
                && ref[idx].state != RS_STATE_FAILED
            ) {
                exp_res = RS_RESULT_EXISTS;
            } else {
                exp_res = RS_RESULT_OK;
                ref[idx].exists = true;
                ref[idx].state = RS_STATE_STARTING;
                ref[idx].policy = pol;
                ref[idx].max_restarts = mr;
                ref[idx].restart_count = 0;
                ref[idx].update_count = 0;
                ref[idx].update_transferred = false;
                ref[idx].update_endpoint = ENDPOINT_NONE;
                ref[idx].sched_max = 6;
                ref[idx].heartbeat_limit = hb;
                ref[idx].missed = 0;
                ref[idx].checkpoint = 0;
                ref[idx].has_checkpoint = false;
                ref[idx].last_crashed = ENDPOINT_NONE;
                ++ref[idx].instance_id;
                ref[idx].endpoint = ep;
                ++next_gen[idx];
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu UP res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 1) {
            /* READY */
            bool stale_id = (rng_next(&rng) % 8) == 0;
            uint64_t cp = (rng_next(&rng) % 3) == 0 ? 0 : (100 + (rng_next(&rng) % 1000));
            uint32_t id = stale_id ? (ref[idx].instance_id + 9) : ref[idx].instance_id;
            int32_t exp_res;

            req.source = ref[idx].endpoint != ENDPOINT_NONE
                ? ref[idx].endpoint
                : make_ep(slot, 1);
            req.type = RS_MESSAGE_READY;
            write_u32(&req.payload[8], id);
            write_u64(&req.payload[16], cp);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists || ref[idx].endpoint == ENDPOINT_NONE) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (
                ref[idx].state != RS_STATE_STARTING
                && ref[idx].state != RS_STATE_RESTARTING
            ) {
                exp_res = RS_RESULT_STATE;
            } else if (stale_id) {
                exp_res = RS_RESULT_STALE;
            } else {
                bool is_restart = ref[idx].state == RS_STATE_RESTARTING;
                bool reuse_preserved =
                    is_restart
                    && ref[idx].policy == RS_POLICY_PRESERVE
                    && ref[idx].has_checkpoint;
                bool will_publish_u64 = !reuse_preserved && (cp != 0);
                bool backend_failed =
                    (ctx.fail_mode == 1)
                    || (ctx.fail_mode == 2 && will_publish_u64)
                    || (ctx.fail_mode == 3 && ref[idx].sched_max != 0);

                if (backend_failed) {
                    exp_res = RS_RESULT_BACKEND;
                } else {
                    if (!reuse_preserved) {
                        ref[idx].checkpoint = cp;
                        ref[idx].has_checkpoint = (cp != 0);
                    }
                    ref[idx].state = RS_STATE_RUNNING;
                    ref[idx].missed = 0;
                    ref[idx].last_crashed = ENDPOINT_NONE;
                    exp_res = RS_RESULT_OK;
                }
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu READY res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 2) {
            /* HEARTBEAT */
            bool has_cp = (rng_next(&rng) % 2) == 0;
            uint64_t cp = 500 + (rng_next(&rng) % 10000);
            int32_t exp_res;

            req.source = ref[idx].endpoint != ENDPOINT_NONE
                ? ref[idx].endpoint
                : make_ep(slot, 1);
            req.type = RS_MESSAGE_HEARTBEAT;
            write_u32(&req.payload[4], has_cp ? RS_HEARTBEAT_FLAG_CHECKPOINT : 0);
            write_u32(&req.payload[8], ref[idx].instance_id);
            write_u64(&req.payload[16], cp);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists || ref[idx].endpoint == ENDPOINT_NONE) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state != RS_STATE_RUNNING) {
                exp_res = RS_RESULT_STATE;
            } else if (has_cp && ctx.fail_mode == 2) {
                exp_res = RS_RESULT_BACKEND;
            } else {
                if (has_cp) {
                    ref[idx].checkpoint = cp;
                    ref[idx].has_checkpoint = true;
                }
                ref[idx].missed = 0;
                exp_res = RS_RESULT_OK;
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu HEARTBEAT res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 3) {
            /* CRASH_REPORT */
            bool provide_rep = (rng_next(&rng) % 4) != 0;
            bool wrong_ep = (rng_next(&rng) % 8) == 0;
            endpoint_t target_old =
                (ref[idx].state == RS_STATE_RESTARTING && ref[idx].endpoint == ENDPOINT_NONE)
                    ? ref[idx].last_crashed
                    : ref[idx].endpoint;
            endpoint_t crashed = (wrong_ep || target_old == ENDPOINT_NONE)
                ? make_ep(slot, next_gen[idx] + 50)
                : target_old;
            endpoint_t repl = provide_rep
                ? make_ep(slot, next_gen[idx])
                : ENDPOINT_NONE;
            int32_t exp_res;

            req.source = admin_ep;
            req.type = RS_MESSAGE_CRASH_REPORT;
            write_u32(&req.payload[4], RS_CRASH_FAULT);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], crashed);
            write_u32(&req.payload[20], repl);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (
                ref[idx].state != RS_STATE_STARTING
                && ref[idx].state != RS_STATE_RUNNING
                && ref[idx].state != RS_STATE_RESTARTING
            ) {
                exp_res = RS_RESULT_STATE;
            } else if (crashed != target_old || target_old == ENDPOINT_NONE) {
                exp_res = RS_RESULT_STALE;
            } else if (
                ref[idx].state == RS_STATE_RESTARTING
                && ref[idx].endpoint == ENDPOINT_NONE
                && repl == ENDPOINT_NONE
            ) {
                exp_res = RS_RESULT_STATE;
            } else {
                bool watchdog_tripped =
                    (ref[idx].state == RS_STATE_RESTARTING && ref[idx].endpoint == ENDPOINT_NONE);

                if (!watchdog_tripped) {
                    ref[idx].last_crashed = ref[idx].endpoint;
                    ref[idx].endpoint = ENDPOINT_NONE;
                    if (ref[idx].policy == RS_POLICY_DISCARD) {
                        ref[idx].checkpoint = 0;
                        ref[idx].has_checkpoint = false;
                    }
                    ++ref[idx].restart_count;
                }
                if (ref[idx].restart_count > ref[idx].max_restarts) {
                    ref[idx].state = RS_STATE_FAILED;
                    ref[idx].missed = 0;
                    ref[idx].checkpoint = 0;
                    ref[idx].has_checkpoint = false;
                } else {
                    ref[idx].state = RS_STATE_RESTARTING;
                    ref[idx].missed = 0;
                    if (!watchdog_tripped) {
                        ++ref[idx].instance_id;
                    }
                    if (repl != ENDPOINT_NONE) {
                        ref[idx].endpoint = repl;
                        ++next_gen[idx];
                    }
                }
                exp_res = RS_RESULT_OK;
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu CRASH res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 4) {
            /* HEARTBEAT_TICK */
            uint32_t ticks = (uint32_t)(1 + (rng_next(&rng) % 3));
            uint32_t exp_triggered = 0;

            req.source = admin_ep;
            req.type = RS_MESSAGE_HEARTBEAT_TICK;
            write_u32(&req.payload[8], ticks);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);
            if (actual_res != RS_RESULT_OK) {
                fprintf(stderr, "seed=%llu step=%zu TICK failed %d\n", (unsigned long long)seed, step, actual_res);
                return 1;
            }
            for (i = 0; i < LABEL_POOL; ++i) {
                if (
                    !ref[i].exists
                    || ref[i].state != RS_STATE_RUNNING
                    || ref[i].heartbeat_limit == 0
                ) {
                    continue;
                }
                if ((uint32_t)ref[i].missed + ticks >= (uint32_t)ref[i].heartbeat_limit) {
                    ref[i].missed = ref[i].heartbeat_limit;
                    ref[i].last_crashed = ref[i].endpoint;
                    ref[i].endpoint = ENDPOINT_NONE;
                    if (ref[i].policy == RS_POLICY_DISCARD) {
                        ref[i].checkpoint = 0;
                        ref[i].has_checkpoint = false;
                    }
                    ++ref[i].restart_count;
                    ++exp_triggered;
                    if (ref[i].restart_count > ref[i].max_restarts) {
                        ref[i].state = RS_STATE_FAILED;
                        ref[i].missed = 0;
                        ref[i].checkpoint = 0;
                        ref[i].has_checkpoint = false;
                    } else {
                        ref[i].state = RS_STATE_RESTARTING;
                        ++ref[i].instance_id;
                    }
                } else {
                    ref[i].missed = (uint8_t)(ref[i].missed + ticks);
                }
            }
            if (read_u32(&rep.payload[32]) != exp_triggered) {
                fprintf(stderr, "seed=%llu step=%zu TICK triggered=%u exp=%u\n", (unsigned long long)seed, step, read_u32(&rep.payload[32]), exp_triggered);
                return 1;
            }
        } else if (op == 5) {
            /* DOWN */
            int32_t exp_res;

            req.source = admin_ep;
            req.type = RS_MESSAGE_DOWN;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state == RS_STATE_STOPPED) {
                exp_res = RS_RESULT_STATE;
            } else {
                ref[idx].state = RS_STATE_STOPPED;
                ref[idx].endpoint = ENDPOINT_NONE;
                ref[idx].update_endpoint = ENDPOINT_NONE;
                ref[idx].update_transferred = false;
                ref[idx].last_crashed = ENDPOINT_NONE;
                ref[idx].missed = 0;
                ref[idx].checkpoint = 0;
                ref[idx].has_checkpoint = false;
                exp_res = RS_RESULT_OK;
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu DOWN res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 6) {
            /* SUBSCRIBE_DEP from either dep_ep or a live managed service */
            bool use_live_svc = (rng_next(&rng) % 2) == 0 && ref[idx].endpoint != ENDPOINT_NONE;
            size_t target_idx = (size_t)(rng_next(&rng) % LABEL_POOL);
            bool wildcard = (rng_next(&rng) % 3) == 0;

            ctx.grant_label = wildcard ? "*" : k_labels[target_idx];
            req.source = use_live_svc ? ref[idx].endpoint : dep_ep;
            req.type = RS_MESSAGE_SUBSCRIBE_DEP;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], wildcard ? 1u : 4u);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);
            if (actual_res != RS_RESULT_OK && actual_res != RS_RESULT_NO_SPACE) {
                fprintf(stderr, "seed=%llu step=%zu SUBSCRIBE_DEP unexpected res=%d\n", (unsigned long long)seed, step, actual_res);
                return 1;
            }
        } else if (op == 7) {
            /* QUERY */
            req.source = dep_ep;
            req.type = RS_MESSAGE_QUERY;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);
            if (ref[idx].exists) {
                if (
                    actual_res != RS_RESULT_OK
                    || rep.payload[12] != ref[idx].state
                    || rep.payload[14] != ref[idx].restart_count
                    || read_u32(&rep.payload[16]) != ref[idx].endpoint
                    || read_u64(&rep.payload[24]) != ref[idx].checkpoint
                    || read_u32(&rep.payload[36]) != (uint32_t)ref[idx].update_count
                ) {
                    fprintf(stderr, "seed=%llu step=%zu QUERY mismatch\n", (unsigned long long)seed, step);
                    return 1;
                }
            } else if (actual_res != RS_RESULT_NOT_FOUND) {
                fprintf(stderr, "seed=%llu step=%zu QUERY expected NOT_FOUND\n", (unsigned long long)seed, step);
                return 1;
            }
        } else if (op == 8) {
            /* UPDATE_BEGIN */
            uint16_t cur_slot = ref[idx].endpoint != ENDPOINT_NONE
                ? (uint16_t)(ref[idx].endpoint & ((1u << ENDPOINT_SLOT_BITS) - 1u))
                : slot;
            uint16_t cand_slot = (cur_slot == slot) ? alt_slot : slot;
            bool wrong_old = (rng_next(&rng) % 8) == 0;
            bool collide_ep = (rng_next(&rng) % 8) == 0;
            endpoint_t old_ep = (wrong_old || ref[idx].endpoint == ENDPOINT_NONE)
                ? make_ep(slot, next_gen[idx] + 70)
                : ref[idx].endpoint;
            endpoint_t new_ep = make_ep(cand_slot, next_gen[idx]);
            size_t other_i = (idx + 1) % LABEL_POOL;
            bool collision = false;
            int32_t exp_res;

            if (collide_ep && ref[other_i].exists && ref[other_i].endpoint != ENDPOINT_NONE) {
                new_ep = ref[other_i].endpoint;
                collision = true;
            } else {
                for (i = 0; i < LABEL_POOL; ++i) {
                    if (
                        ref[i].exists
                        && (ref[i].endpoint == new_ep || ref[i].update_endpoint == new_ep)
                    ) {
                        collision = true;
                        break;
                    }
                }
            }
            req.source = admin_ep;
            req.type = RS_MESSAGE_UPDATE_BEGIN;
            write_u32(&req.payload[4], (rng_next(&rng) % 2) == 0 ? 0u : RS_LU_FLAG_STATELESS);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], old_ep);
            write_u32(&req.payload[20], new_ep);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state != RS_STATE_RUNNING || ref[idx].update_endpoint != ENDPOINT_NONE) {
                exp_res = RS_RESULT_STATE;
            } else if (old_ep != ref[idx].endpoint) {
                exp_res = RS_RESULT_STALE;
            } else if (collision) {
                exp_res = RS_RESULT_EXISTS;
            } else {
                exp_res = RS_RESULT_OK;
                ref[idx].state = RS_STATE_UPDATING;
                ref[idx].update_endpoint = new_ep;
                ref[idx].update_transferred = false;
                ++next_gen[idx];
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu UPDATE_BEGIN res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 9) {
            /* UPDATE_TRANSFER */
            endpoint_t old_ep = ref[idx].endpoint != ENDPOINT_NONE ? ref[idx].endpoint : make_ep(slot, 1);
            endpoint_t new_ep = ref[idx].update_endpoint != ENDPOINT_NONE ? ref[idx].update_endpoint : make_ep(alt_slot, 1);
            int32_t exp_res;

            req.source = admin_ep;
            req.type = RS_MESSAGE_UPDATE_TRANSFER;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], old_ep);
            write_u32(&req.payload[20], new_ep);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state != RS_STATE_UPDATING || ref[idx].update_transferred) {
                exp_res = RS_RESULT_STATE;
            } else {
                ref[idx].update_transferred = true;
                exp_res = RS_RESULT_OK;
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu UPDATE_TRANSFER res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else if (op == 10) {
            /* UPDATE_COMMIT */
            endpoint_t old_ep = ref[idx].endpoint != ENDPOINT_NONE ? ref[idx].endpoint : make_ep(slot, 1);
            endpoint_t new_ep = ref[idx].update_endpoint != ENDPOINT_NONE ? ref[idx].update_endpoint : make_ep(alt_slot, 1);
            int32_t exp_res;

            req.source = admin_ep;
            req.type = RS_MESSAGE_UPDATE_COMMIT;
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], old_ep);
            write_u32(&req.payload[20], new_ep);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state != RS_STATE_UPDATING) {
                exp_res = RS_RESULT_STATE;
            } else if (ctx.fail_mode == 1 || (ctx.fail_mode == 3 && ref[idx].sched_max != 0)) {
                exp_res = RS_RESULT_BACKEND;
            } else {
                exp_res = RS_RESULT_OK;
                ref[idx].endpoint = ref[idx].update_endpoint;
                ref[idx].update_endpoint = ENDPOINT_NONE;
                ref[idx].update_transferred = false;
                ref[idx].state = RS_STATE_RUNNING;
                ref[idx].missed = 0;
                ref[idx].last_crashed = ENDPOINT_NONE;
                ++ref[idx].instance_id;
                if (ref[idx].update_count < UINT16_MAX) {
                    ++ref[idx].update_count;
                }
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu UPDATE_COMMIT res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        } else {
            /* UPDATE_ABORT */
            endpoint_t old_ep = ref[idx].endpoint != ENDPOINT_NONE ? ref[idx].endpoint : make_ep(slot, 1);
            endpoint_t new_ep = ref[idx].update_endpoint != ENDPOINT_NONE ? ref[idx].update_endpoint : make_ep(alt_slot, 1);
            int32_t exp_res;

            req.source = admin_ep;
            req.type = RS_MESSAGE_UPDATE_ABORT;
            write_u32(&req.payload[4], 1u);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], 4);
            write_u32(&req.payload[16], old_ep);
            write_u32(&req.payload[20], new_ep);
            rs_handle_request(&sut, &backend, &req, &rep);
            actual_res = (int32_t)read_u32(&rep.payload[8]);

            if (!ref[idx].exists) {
                exp_res = RS_RESULT_NOT_FOUND;
            } else if (ref[idx].state != RS_STATE_UPDATING) {
                exp_res = RS_RESULT_STATE;
            } else {
                exp_res = RS_RESULT_OK;
                ref[idx].state = RS_STATE_RUNNING;
                ref[idx].update_endpoint = ENDPOINT_NONE;
                ref[idx].update_transferred = false;
            }
            if (actual_res != exp_res) {
                fprintf(stderr, "seed=%llu step=%zu UPDATE_ABORT res=%d exp=%d\n", (unsigned long long)seed, step, actual_res, exp_res);
                return 1;
            }
        }

        if (!check_invariants(&sut, &ctx, ref, seed, step)) {
            return 1;
        }
    }
    return 0;
}
