#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/ds.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "servers/ds/ds_core.h"

enum {
    MODEL_STEPS = 16384,
    MODEL_KEY_POOL = 24,
    MODEL_PATTERN_POOL = 12,
    MODEL_PEER_POOL = 20,
};

static const uint64_t MODEL_SEED = UINT64_C(0x44534d4f44454c01);

static uint64_t rng_next(uint64_t *state)
{
    uint64_t x = *state;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * UINT64_C(2685821657736338717);
}

static micros_endpoint_t make_endpoint(uint16_t slot, uint32_t generation)
{
    return (generation << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64(const uint8_t *bytes)
{
    return (uint64_t)read_u32(bytes)
        | ((uint64_t)read_u32(bytes + 4) << 32);
}

static void write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64(uint8_t *bytes, uint64_t value)
{
    write_u32(bytes, (uint32_t)value);
    write_u32(bytes + 4, (uint32_t)(value >> 32));
}

struct ref_entry {
    bool active;
    char key[MICROS_DS_KEY_BUFFER_SIZE];
    uint8_t key_length;
    uint32_t type;
    uint32_t flags;
    micros_endpoint_t owner;
    uint64_t revision;
    uint64_t scalar_value;
    uint8_t value[MICROS_DS_VALUE_SIZE_MAX];
    uint16_t value_length;
};

struct ref_sub_pattern {
    bool active;
    bool prefix;
    uint8_t literal_length;
    uint32_t flags;
    uint32_t sub_id;
    char pattern[MICROS_DS_KEY_BUFFER_SIZE];
};

struct ref_event {
    char key[MICROS_DS_KEY_BUFFER_SIZE];
    uint8_t key_length;
    uint32_t kind;
    uint32_t entry_type;
    micros_endpoint_t owner;
    uint64_t revision;
};

struct ref_subscriber {
    bool active;
    bool notified;
    bool overflow;
    micros_endpoint_t endpoint;
    struct ref_sub_pattern subs[MICROS_DS_SUBSCRIPTIONS_PER_CLIENT];
    size_t sub_count;
    struct ref_event events[MICROS_DS_SUBSCRIBER_EVENT_CAPACITY];
    size_t event_head;
    size_t event_count;
};

struct ref_model {
    micros_endpoint_t self_endpoint;
    micros_endpoint_t controller_endpoint;
    uint64_t next_revision;
    uint32_t next_sub_gen;
    struct ref_entry entries[MICROS_DS_ENTRY_CAPACITY];
    struct ref_subscriber subscribers[MICROS_DS_SUBSCRIBER_CAPACITY];
};

struct io_harness {
    uint8_t key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;
    uint8_t val_buf[MICROS_DS_VALUE_SIZE_MAX];
    size_t val_len;
    bool fail_key_grant;
    bool fail_val_grant;
    bool reject_notify;
    micros_endpoint_t notify_log[32];
    size_t notify_count;
};

static enum micros_ds_io_result harness_copy(
    void *context,
    enum micros_ds_copy_direction direction,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *local,
    size_t length
)
{
    struct io_harness *h = context;

    (void)caller;
    if (grant == 1) {
        if (h->fail_key_grant || length > sizeof(h->key_buf)) {
            return MICROS_DS_IO_REJECTED;
        }
        if (direction == MICROS_DS_COPY_FROM_CALLER) {
            memcpy(local, h->key_buf, length);
        } else {
            memcpy(h->key_buf, local, length);
            h->key_len = length;
        }
        return MICROS_DS_IO_OK;
    }
    if (grant == 2) {
        if (h->fail_val_grant || length > sizeof(h->val_buf)) {
            return MICROS_DS_IO_REJECTED;
        }
        if (direction == MICROS_DS_COPY_FROM_CALLER) {
            memcpy(local, h->val_buf, length);
        } else {
            memcpy(h->val_buf, local, length);
            h->val_len = length;
        }
        return MICROS_DS_IO_OK;
    }
    return MICROS_DS_IO_REJECTED;
}

static enum micros_ds_io_result harness_notify(
    void *context,
    micros_endpoint_t target
)
{
    struct io_harness *h = context;

    if (h->reject_notify) {
        return MICROS_DS_IO_REJECTED;
    }
    if (h->notify_count < 32) {
        h->notify_log[h->notify_count++] = target;
    }
    return MICROS_DS_IO_OK;
}

static bool ref_visible(
    const struct ref_model *ref,
    uint32_t flags,
    micros_endpoint_t owner,
    micros_endpoint_t viewer
)
{
    return (flags & MICROS_DS_FLAG_PUBLIC) != 0
        || owner == viewer
        || viewer == ref->controller_endpoint;
}

static bool ref_pattern_match(
    const struct ref_sub_pattern *p,
    const char *key,
    uint8_t key_len
)
{
    if (!p->active) {
        return false;
    }
    if (p->prefix) {
        return key_len >= p->literal_length
            && memcmp(p->pattern, key, p->literal_length) == 0;
    }
    return key_len == p->literal_length
        && memcmp(p->pattern, key, key_len) == 0;
}

static void ref_enqueue(
    struct ref_subscriber *s,
    const char *key,
    uint8_t key_len,
    uint32_t kind,
    uint32_t entry_type,
    micros_endpoint_t owner,
    uint64_t revision
)
{
    size_t i;
    size_t tail;

    for (i = 0; i < s->event_count; ++i) {
        size_t idx = (s->event_head + i) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
        if (
            s->events[idx].key_length == key_len
            && memcmp(s->events[idx].key, key, key_len) == 0
        ) {
            s->events[idx].kind = kind;
            s->events[idx].entry_type = entry_type;
            s->events[idx].owner = owner;
            s->events[idx].revision = revision;
            return;
        }
    }
    if (s->event_count >= MICROS_DS_SUBSCRIBER_EVENT_CAPACITY) {
        s->overflow = true;
        return;
    }
    tail = (s->event_head + s->event_count) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
    memset(&s->events[tail], 0, sizeof(s->events[tail]));
    memcpy(s->events[tail].key, key, key_len);
    s->events[tail].key_length = key_len;
    s->events[tail].kind = kind;
    s->events[tail].entry_type = entry_type;
    s->events[tail].owner = owner;
    s->events[tail].revision = revision;
    ++s->event_count;
}

static void ref_dispatch_change(
    struct ref_model *ref,
    struct io_harness *ref_io,
    const char *key,
    uint8_t key_len,
    uint32_t old_type,
    uint32_t new_type,
    micros_endpoint_t old_owner,
    bool was_public,
    micros_endpoint_t new_owner,
    bool is_public,
    bool exists_now,
    uint32_t kind,
    uint64_t revision
)
{
    size_t i;

    for (i = 0; i < MICROS_DS_SUBSCRIBER_CAPACITY; ++i) {
        struct ref_subscriber *s = &ref->subscribers[i];
        bool matched = false;
        bool want_notify = false;
        bool vis_before;
        bool vis_after;
        size_t j;

        if (!s->active) {
            continue;
        }
        for (j = 0; j < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++j) {
            if (ref_pattern_match(&s->subs[j], key, key_len)) {
                matched = true;
                if ((s->subs[j].flags & MICROS_DS_SUB_NOTIFY) != 0) {
                    want_notify = true;
                }
            }
        }
        if (!matched) {
            continue;
        }
        vis_before = old_owner != MICROS_ENDPOINT_NONE
            && ref_visible(
                ref,
                was_public ? MICROS_DS_FLAG_PUBLIC : 0,
                old_owner,
                s->endpoint
            );
        vis_after = exists_now
            && ref_visible(
                ref,
                is_public ? MICROS_DS_FLAG_PUBLIC : 0,
                new_owner,
                s->endpoint
            );
        if (!vis_before && !vis_after) {
            continue;
        }
        ref_enqueue(
            s,
            key,
            key_len,
            vis_after
                ? (vis_before ? kind : MICROS_DS_EVENT_PUBLISHED)
                : MICROS_DS_EVENT_UNPUBLISHED,
            vis_after ? new_type : old_type,
            vis_after ? new_owner : old_owner,
            revision
        );
        if (want_notify && !s->notified && !ref_io->reject_notify) {
            if (ref_io->notify_count < 32) {
                ref_io->notify_log[ref_io->notify_count++] = s->endpoint;
            }
            s->notified = true;
        }
    }
}

static struct ref_entry *ref_find_entry(
    struct ref_model *ref,
    const char *key,
    uint8_t key_len
)
{
    size_t i;

    for (i = 0; i < MICROS_DS_ENTRY_CAPACITY; ++i) {
        if (
            ref->entries[i].active
            && ref->entries[i].key_length == key_len
            && memcmp(ref->entries[i].key, key, key_len) == 0
        ) {
            return &ref->entries[i];
        }
    }
    return NULL;
}

static struct ref_subscriber *ref_find_sub(
    struct ref_model *ref,
    micros_endpoint_t ep
)
{
    size_t i;

    for (i = 0; i < MICROS_DS_SUBSCRIBER_CAPACITY; ++i) {
        if (ref->subscribers[i].active && ref->subscribers[i].endpoint == ep) {
            return &ref->subscribers[i];
        }
    }
    return NULL;
}

static bool notify_sets_equal(
    const micros_endpoint_t *a,
    size_t an,
    const micros_endpoint_t *b,
    size_t bn
)
{
    bool matched[32];
    size_t i;
    size_t j;

    if (an != bn) {
        return false;
    }
    memset(matched, 0, sizeof(matched));
    for (i = 0; i < an; ++i) {
        bool found = false;

        for (j = 0; j < bn; ++j) {
            if (!matched[j] && a[i] == b[j]) {
                matched[j] = true;
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

static struct micros_ds_state sut;
static struct ref_model ref;

static const char *const KEY_POOL[MODEL_KEY_POOL] = {
    "service.vm", "service.pm", "service.tty", "service.ramfs",
    "service.vfs", "service.ds", "service.sched", "service.rs",
    "driver.blk0", "driver.blk1", "driver.net0", "driver.uart",
    "cfg.alpha", "cfg.beta", "cfg.gamma", "cfg.delta",
    "priv.one", "priv.two", "priv.three", "priv.four",
    "misc.a", "misc.b", "misc.c", "misc.d",
};

static const char *const PATTERN_POOL[MODEL_PATTERN_POOL] = {
    "*", "service.*", "driver.*", "cfg.*",
    "priv.*", "service.vfs", "driver.blk0", "misc.*",
    "service.pm", "service.ds", "cfg.alpha", "misc.a",
};

static bool compare_reply(
    uint32_t step,
    const struct micros_ipc_message *got,
    enum micros_ds_result expected_result,
    uint32_t expected_aux0,
    uint32_t expected_aux1,
    uint32_t expected_aux2,
    micros_endpoint_t expected_owner,
    uint32_t expected_aux3,
    uint64_t expected_rev,
    uint64_t expected_scalar,
    bool check_aux0_exact
)
{
    enum micros_ds_result got_result =
        (enum micros_ds_result)(int32_t)read_u32(&got->payload[8]);

    if (got_result != expected_result) {
        fprintf(
            stderr,
            "seed=0x%llx step=%u: result mismatch got=%d expected=%d\n",
            (unsigned long long)MODEL_SEED,
            step,
            (int)got_result,
            (int)expected_result
        );
        return false;
    }
    if (
        (check_aux0_exact && read_u32(&got->payload[12]) != expected_aux0)
        || read_u32(&got->payload[16]) != expected_aux1
        || read_u32(&got->payload[20]) != expected_aux2
        || read_u32(&got->payload[24]) != expected_owner
        || read_u32(&got->payload[28]) != expected_aux3
        || read_u64(&got->payload[32]) != expected_rev
        || read_u64(&got->payload[40]) != expected_scalar
    ) {
        fprintf(
            stderr,
            "seed=0x%llx step=%u: reply fields mismatch\n",
            (unsigned long long)MODEL_SEED,
            step
        );
        return false;
    }
    return true;
}

int main(void)
{
    uint64_t rng = MODEL_SEED;
    micros_endpoint_t peers[MODEL_PEER_POOL];
    micros_endpoint_t ds_ep = make_endpoint(6, 1);
    micros_endpoint_t ctrl = make_endpoint(2, 1);
    uint32_t step;

    peers[0] = ctrl;
    peers[1] = make_endpoint(7, 1);
    peers[2] = make_endpoint(7, 2); /* Same slot, higher generation */
    for (step = 3; step < MODEL_PEER_POOL; ++step) {
        peers[step] = make_endpoint((uint16_t)(5 + step), 1);
    }

    memset(&ref, 0, sizeof(ref));
    ref.self_endpoint = ds_ep;
    ref.controller_endpoint = ctrl;
    ref.next_revision = 1;
    ref.next_sub_gen = 1;

    if (micros_ds_initialize(&sut, ds_ep, ctrl) != MICROS_DS_MODEL_OK) {
        return 1;
    }

    for (step = 0; step < MODEL_STEPS; ++step) {
        uint64_t r = rng_next(&rng);
        uint32_t op = (uint32_t)(r % 7);
        micros_endpoint_t caller = peers[(r >> 8) % MODEL_PEER_POOL];
        struct io_harness sut_io;
        struct io_harness ref_io;
        struct micros_ds_io ds_io = {&sut_io, harness_copy, harness_notify};
        struct micros_ipc_message req;
        struct micros_ipc_message reply;

        memset(&sut_io, 0, sizeof(sut_io));
        memset(&ref_io, 0, sizeof(ref_io));
        memset(&req, 0, sizeof(req));
        req.source = caller;
        sut_io.fail_key_grant = ((r >> 16) & 31) == 0;
        sut_io.fail_val_grant = ((r >> 21) & 31) == 0;
        sut_io.reject_notify = ((r >> 26) & 15) == 0;
        ref_io.fail_key_grant = sut_io.fail_key_grant;
        ref_io.fail_val_grant = sut_io.fail_val_grant;
        ref_io.reject_notify = sut_io.reject_notify;

        if (op == 0) {
            /* PUBLISH */
            const char *key = KEY_POOL[(r >> 32) % MODEL_KEY_POOL];
            uint8_t klen = (uint8_t)strlen(key);
            uint32_t etype = (uint32_t)(((r >> 40) % 4) + 1);
            uint32_t flags = (uint32_t)((r >> 44) & MICROS_DS_PUBLISH_FLAG_MASK);
            micros_endpoint_t target = (flags & MICROS_DS_FLAG_REPLACE_OWNER)
                ? peers[(r >> 48) % MODEL_PEER_POOL]
                : MICROS_ENDPOINT_NONE;
            uint64_t scalar = 0;
            uint32_t vlen = 0;
            struct ref_entry *re;
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint32_t exp_a0 = 0;
            uint32_t exp_a1 = 0;
            micros_endpoint_t exp_owner = 0;
            uint64_t exp_rev = 0;

            memcpy(sut_io.key_buf, key, klen);
            if (etype == MICROS_DS_TYPE_ENDPOINT) {
                scalar = peers[(r >> 52) % MODEL_PEER_POOL];
            } else if (etype == MICROS_DS_TYPE_U32) {
                scalar = (uint32_t)rng_next(&rng);
            } else if (etype == MICROS_DS_TYPE_U64) {
                scalar = rng_next(&rng);
            } else {
                vlen = (uint32_t)((rng_next(&rng) % 32) + 1);
                memset(sut_io.val_buf, (int)(step & 0xff), vlen);
            }

            req.type = MICROS_DS_MESSAGE_PUBLISH;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[4], etype);
            write_u32(&req.payload[8], flags);
            write_u32(&req.payload[12], 1);
            write_u32(&req.payload[16], klen);
            write_u32(&req.payload[20], etype == MICROS_DS_TYPE_MEM ? 2 : MICROS_GRANT_NONE);
            write_u32(&req.payload[24], vlen);
            write_u32(&req.payload[28], target);
            write_u64(&req.payload[32], scalar);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            /* Reference */
            if ((flags & MICROS_DS_FLAG_REPLACE_OWNER) && caller != ctrl) {
                exp_res = MICROS_DS_RESULT_ACCESS;
            } else if (ref_io.fail_key_grant) {
                exp_res = MICROS_DS_RESULT_GRANT;
            } else {
                micros_endpoint_t new_owner =
                    (flags & MICROS_DS_FLAG_REPLACE_OWNER) ? target : caller;

                re = ref_find_entry(&ref, key, klen);
                if (re != NULL && !(flags & MICROS_DS_FLAG_REPLACE_OWNER)) {
                    if (re->owner != caller) {
                        exp_res = MICROS_DS_RESULT_ACCESS;
                    } else if (!(flags & MICROS_DS_FLAG_OVERWRITE)) {
                        exp_res = MICROS_DS_RESULT_EXISTS;
                    }
                }
                if (exp_res == MICROS_DS_RESULT_OK && re == NULL) {
                    size_t i;
                    for (i = 0; i < MICROS_DS_ENTRY_CAPACITY; ++i) {
                        if (!ref.entries[i].active) {
                            re = &ref.entries[i];
                            break;
                        }
                    }
                    if (re == NULL) {
                        exp_res = MICROS_DS_RESULT_NO_SPACE;
                    }
                }
                if (exp_res == MICROS_DS_RESULT_OK && etype == MICROS_DS_TYPE_MEM && ref_io.fail_val_grant) {
                    exp_res = MICROS_DS_RESULT_GRANT;
                }
                if (exp_res == MICROS_DS_RESULT_OK) {
                    bool existed = re->active;
                    micros_endpoint_t old_owner = existed ? re->owner : MICROS_ENDPOINT_NONE;
                    uint32_t old_type = existed ? re->type : MICROS_DS_TYPE_NONE;
                    bool was_pub = existed && (re->flags & MICROS_DS_FLAG_PUBLIC) != 0;
                    uint32_t kind = !existed
                        ? MICROS_DS_EVENT_PUBLISHED
                        : (old_owner != new_owner
                            ? MICROS_DS_EVENT_OWNER_REPLACED
                            : MICROS_DS_EVENT_UPDATED);

                    re->active = true;
                    memcpy(re->key, key, klen);
                    re->key_length = klen;
                    re->type = etype;
                    re->flags = flags & MICROS_DS_STORED_FLAG_MASK;
                    re->owner = new_owner;
                    re->revision = ref.next_revision++;
                    re->scalar_value = scalar;
                    re->value_length = (uint16_t)vlen;
                    if (vlen != 0) {
                        memcpy(re->value, sut_io.val_buf, vlen);
                    }
                    ref_dispatch_change(
                        &ref,
                        &ref_io,
                        key,
                        klen,
                        old_type,
                        etype,
                        old_owner,
                        was_pub,
                        new_owner,
                        (re->flags & MICROS_DS_FLAG_PUBLIC) != 0,
                        true,
                        kind,
                        re->revision
                    );
                    exp_a0 = re->type;
                    exp_a1 = re->flags;
                    exp_owner = re->owner;
                    exp_rev = re->revision;
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, exp_a0, exp_a1, 0,
                    exp_owner, 0, exp_rev, 0, true
                )
            ) {
                return 1;
            }
        } else if (op == 1) {
            /* RETRIEVE */
            const char *key = KEY_POOL[(r >> 32) % MODEL_KEY_POOL];
            uint8_t klen = (uint8_t)strlen(key);
            uint32_t vcap = ((r >> 40) & 3) == 0 ? 0 : (uint32_t)(((r >> 42) % 64) + 1);
            struct ref_entry *re;
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint32_t exp_a0 = 0, exp_a1 = 0, exp_a2 = 0;
            micros_endpoint_t exp_owner = 0;
            uint64_t exp_rev = 0, exp_scalar = 0;

            memcpy(sut_io.key_buf, key, klen);
            req.type = MICROS_DS_MESSAGE_RETRIEVE;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], klen);
            write_u32(&req.payload[16], vcap != 0 ? 2 : MICROS_GRANT_NONE);
            write_u32(&req.payload[20], vcap);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            if (ref_io.fail_key_grant) {
                exp_res = MICROS_DS_RESULT_GRANT;
            } else {
                re = ref_find_entry(&ref, key, klen);
                if (re == NULL) {
                    exp_res = MICROS_DS_RESULT_NOT_FOUND;
                } else if (!ref_visible(&ref, re->flags, re->owner, caller)) {
                    exp_res = MICROS_DS_RESULT_ACCESS;
                } else if (re->type == MICROS_DS_TYPE_MEM && (vcap == 0 || vcap < re->value_length)) {
                    exp_res = MICROS_DS_RESULT_TOO_BIG;
                    exp_a0 = re->type;
                    exp_a1 = re->flags;
                    exp_a2 = re->value_length;
                    exp_owner = re->owner;
                    exp_rev = re->revision;
                } else if (re->type == MICROS_DS_TYPE_MEM && ref_io.fail_val_grant) {
                    exp_res = MICROS_DS_RESULT_GRANT;
                } else {
                    exp_a0 = re->type;
                    exp_a1 = re->flags;
                    exp_a2 = re->value_length;
                    exp_owner = re->owner;
                    exp_rev = re->revision;
                    exp_scalar = re->scalar_value;
                    if (
                        re->type == MICROS_DS_TYPE_MEM
                        && (
                            sut_io.val_len != re->value_length
                            || memcmp(sut_io.val_buf, re->value, re->value_length) != 0
                        )
                    ) {
                        fprintf(stderr, "step=%u: MEM value mismatch\n", step);
                        return 1;
                    }
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, exp_a0, exp_a1, exp_a2,
                    exp_owner, 0, exp_rev, exp_scalar, true
                )
            ) {
                return 1;
            }
        } else if (op == 2) {
            /* UNPUBLISH */
            const char *key = KEY_POOL[(r >> 32) % MODEL_KEY_POOL];
            uint8_t klen = (uint8_t)strlen(key);
            uint32_t flags = ((r >> 40) & 3) == 0 ? MICROS_DS_FLAG_REPLACE_OWNER : 0;
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint64_t exp_rev = 0;

            memcpy(sut_io.key_buf, key, klen);
            req.type = MICROS_DS_MESSAGE_UNPUBLISH;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[4], flags);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], klen);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            if ((flags & MICROS_DS_FLAG_REPLACE_OWNER) && caller != ctrl) {
                exp_res = MICROS_DS_RESULT_ACCESS;
            } else if (ref_io.fail_key_grant) {
                exp_res = MICROS_DS_RESULT_GRANT;
            } else {
                struct ref_entry *re = ref_find_entry(&ref, key, klen);

                if (re == NULL) {
                    exp_res = MICROS_DS_RESULT_NOT_FOUND;
                } else if (!(flags & MICROS_DS_FLAG_REPLACE_OWNER) && re->owner != caller) {
                    exp_res = MICROS_DS_RESULT_ACCESS;
                } else {
                    micros_endpoint_t old_owner = re->owner;
                    bool was_pub = (re->flags & MICROS_DS_FLAG_PUBLIC) != 0;
                    uint32_t etype = re->type;

                    exp_rev = ref.next_revision++;
                    re->active = false;
                    ref_dispatch_change(
                        &ref,
                        &ref_io,
                        key,
                        klen,
                        etype,
                        MICROS_DS_TYPE_NONE,
                        old_owner,
                        was_pub,
                        MICROS_ENDPOINT_NONE,
                        false,
                        false,
                        MICROS_DS_EVENT_UNPUBLISHED,
                        exp_rev
                    );
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, 0, 0, 0, 0, 0, exp_rev, 0, true
                )
            ) {
                return 1;
            }
        } else if (op == 3) {
            /* SUBSCRIBE */
            const char *pat = PATTERN_POOL[(r >> 32) % MODEL_PATTERN_POOL];
            uint8_t plen = (uint8_t)strlen(pat);
            uint32_t flags = (uint32_t)((r >> 40) & MICROS_DS_SUB_FLAG_MASK);
            bool prefix = pat[plen - 1] == '*';
            uint8_t lit_len = prefix ? (uint8_t)(plen - 1) : plen;
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint32_t exp_sub_id = 0;
            uint32_t exp_initial = 0;

            memcpy(sut_io.key_buf, pat, plen);
            req.type = MICROS_DS_MESSAGE_SUBSCRIBE;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[4], flags);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], plen);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            if (ref_io.fail_key_grant) {
                exp_res = MICROS_DS_RESULT_GRANT;
            } else {
                struct ref_subscriber *s = ref_find_sub(&ref, caller);
                size_t i;

                if (s != NULL) {
                    for (i = 0; i < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
                        if (
                            s->subs[i].active
                            && s->subs[i].prefix == prefix
                            && s->subs[i].literal_length == lit_len
                            && memcmp(s->subs[i].pattern, pat, lit_len) == 0
                        ) {
                            exp_res = MICROS_DS_RESULT_EXISTS;
                            break;
                        }
                    }
                    if (exp_res == MICROS_DS_RESULT_OK && s->sub_count >= MICROS_DS_SUBSCRIPTIONS_PER_CLIENT) {
                        exp_res = MICROS_DS_RESULT_NO_SPACE;
                    }
                } else {
                    for (i = 0; i < MICROS_DS_SUBSCRIBER_CAPACITY; ++i) {
                        if (!ref.subscribers[i].active) {
                            s = &ref.subscribers[i];
                            break;
                        }
                    }
                    if (s == NULL) {
                        exp_res = MICROS_DS_RESULT_NO_SPACE;
                    }
                }
                if (exp_res == MICROS_DS_RESULT_OK) {
                    size_t chosen = 0;

                    if (!s->active) {
                        memset(s, 0, sizeof(*s));
                        s->active = true;
                        s->endpoint = caller;
                    }
                    for (i = 0; i < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
                        if (!s->subs[i].active) {
                            chosen = i;
                            break;
                        }
                    }
                    s->subs[chosen].active = true;
                    s->subs[chosen].prefix = prefix;
                    s->subs[chosen].literal_length = lit_len;
                    s->subs[chosen].flags = flags;
                    memcpy(s->subs[chosen].pattern, pat, lit_len);
                    s->subs[chosen].sub_id = (ref.next_sub_gen << 8) | (uint32_t)chosen;
                    ref.next_sub_gen = ref.next_sub_gen == UINT32_C(0x00ffffff)
                        ? 1
                        : ref.next_sub_gen + 1;
                    exp_sub_id = s->subs[chosen].sub_id;
                    ++s->sub_count;

                    if ((flags & MICROS_DS_SUB_INITIAL) != 0) {
                        for (i = 0; i < MICROS_DS_ENTRY_CAPACITY; ++i) {
                            struct ref_entry *e = &ref.entries[i];
                            size_t before = s->event_count;
                            bool already = false;
                            size_t k;

                            if (
                                !e->active
                                || !ref_visible(&ref, e->flags, e->owner, caller)
                                || !ref_pattern_match(&s->subs[chosen], e->key, e->key_length)
                            ) {
                                continue;
                            }
                            for (k = 0; k < s->event_count; ++k) {
                                size_t idx = (s->event_head + k) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
                                if (
                                    s->events[idx].key_length == e->key_length
                                    && memcmp(s->events[idx].key, e->key, e->key_length) == 0
                                ) {
                                    already = true;
                                    break;
                                }
                            }
                            ref_enqueue(
                                s,
                                e->key,
                                e->key_length,
                                MICROS_DS_EVENT_PUBLISHED,
                                e->type,
                                e->owner,
                                e->revision
                            );
                            if (already || s->event_count > before) {
                                ++exp_initial;
                            }
                        }
                    }
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, exp_sub_id, exp_initial, 0,
                    0, 0, 0, 0, false
                )
            ) {
                return 1;
            }
            /* Synchronize ref's sub_id with SUT's actual slot choice if OK */
            if (exp_res == MICROS_DS_RESULT_OK) {
                struct ref_subscriber *s = ref_find_sub(&ref, caller);
                size_t i;
                for (i = 0; i < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
                    if (s->subs[i].active && s->subs[i].sub_id == exp_sub_id) {
                        s->subs[i].sub_id = read_u32(&reply.payload[12]);
                        break;
                    }
                }
            }
        } else if (op == 4) {
            /* UNSUBSCRIBE */
            struct ref_subscriber *s = ref_find_sub(&ref, caller);
            uint32_t sub_id = UINT32_C(0x00010000);
            enum micros_ds_result exp_res = MICROS_DS_RESULT_NOT_FOUND;

            if (s != NULL && ((r >> 32) & 3) != 0) {
                size_t i;
                for (i = 0; i < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
                    if (s->subs[i].active) {
                        sub_id = s->subs[i].sub_id;
                        break;
                    }
                }
            }
            req.type = MICROS_DS_MESSAGE_UNSUBSCRIBE;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[8], sub_id);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            if (s != NULL) {
                size_t i;
                for (i = 0; i < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
                    if (s->subs[i].active && s->subs[i].sub_id == sub_id) {
                        memset(&s->subs[i], 0, sizeof(s->subs[i]));
                        --s->sub_count;
                        if (s->sub_count == 0) {
                            memset(s, 0, sizeof(*s));
                        }
                        exp_res = MICROS_DS_RESULT_OK;
                        break;
                    }
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, 0, 0, 0, 0, 0, 0, 0, true
                )
            ) {
                return 1;
            }
        } else if (op == 5) {
            /* CHECK */
            struct ref_subscriber *s = ref_find_sub(&ref, caller);
            uint32_t kcap = (s != NULL && s->event_count == 1 && ((r >> 32) & 7) == 0)
                ? 2
                : MICROS_DS_KEY_BUFFER_SIZE;
            enum micros_ds_result got_res;
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint32_t exp_a3 = 0;

            req.type = MICROS_DS_MESSAGE_CHECK;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[8], 1);
            write_u32(&req.payload[12], kcap);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }
            got_res = (enum micros_ds_result)(int32_t)read_u32(&reply.payload[8]);

            if (s == NULL || s->event_count == 0) {
                exp_res = MICROS_DS_RESULT_EMPTY;
                if (s != NULL) {
                    if (s->overflow) {
                        exp_a3 = MICROS_DS_CHECK_FLAG_OVERFLOW;
                        s->overflow = false;
                    }
                    s->notified = false;
                }
                if (got_res != exp_res || read_u32(&reply.payload[28]) != exp_a3) {
                    fprintf(
                        stderr,
                        "seed=0x%llx step=%u: CHECK empty mismatch res=%d/%d aux3=0x%x/0x%x\n",
                        (unsigned long long)MODEL_SEED,
                        step,
                        (int)got_res,
                        (int)exp_res,
                        read_u32(&reply.payload[28]),
                        exp_a3
                    );
                    return 1;
                }
            } else if (kcap < s->events[s->event_head].key_length) {
                if (
                    got_res != MICROS_DS_RESULT_TOO_BIG
                    || read_u32(&reply.payload[20]) != s->events[s->event_head].key_length
                ) {
                    fprintf(
                        stderr,
                        "seed=0x%llx step=%u: CHECK TOO_BIG mismatch res=%d\n",
                        (unsigned long long)MODEL_SEED,
                        step,
                        (int)got_res
                    );
                    return 1;
                }
            } else if (ref_io.fail_key_grant) {
                if (got_res != MICROS_DS_RESULT_GRANT) {
                    fprintf(
                        stderr,
                        "seed=0x%llx step=%u: CHECK GRANT mismatch res=%d\n",
                        (unsigned long long)MODEL_SEED,
                        step,
                        (int)got_res
                    );
                    return 1;
                }
            } else {
                bool ovf = s->overflow;
                bool matched_ev = false;
                size_t pos;

                if (got_res != MICROS_DS_RESULT_OK) {
                    fprintf(
                        stderr,
                        "seed=0x%llx step=%u: CHECK expected OK got=%d\n",
                        (unsigned long long)MODEL_SEED,
                        step,
                        (int)got_res
                    );
                    return 1;
                }
                for (pos = 0; pos < s->event_count; ++pos) {
                    size_t idx = (s->event_head + pos) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
                    struct ref_event *ev = &s->events[idx];

                    if (
                        ev->key_length == sut_io.key_len
                        && memcmp(ev->key, sut_io.key_buf, ev->key_length) == 0
                    ) {
                        size_t shift;

                        if (
                            read_u32(&reply.payload[12]) != ev->kind
                            || read_u32(&reply.payload[16]) != ev->entry_type
                            || read_u32(&reply.payload[20]) != ev->key_length
                            || read_u32(&reply.payload[24]) != ev->owner
                            || read_u64(&reply.payload[32]) != ev->revision
                        ) {
                            fprintf(
                                stderr,
                                "seed=0x%llx step=%u: CHECK event field mismatch for key %.*s\n",
                                (unsigned long long)MODEL_SEED,
                                step,
                                (int)ev->key_length,
                                ev->key
                            );
                            return 1;
                        }
                        for (shift = pos; shift + 1 < s->event_count; ++shift) {
                            size_t dst = (s->event_head + shift) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
                            size_t src = (s->event_head + shift + 1) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY;
                            s->events[dst] = s->events[src];
                        }
                        --s->event_count;
                        s->overflow = false;
                        if (s->event_count == 0) {
                            s->notified = false;
                        }
                        exp_a3 = (uint32_t)s->event_count
                            | (ovf ? MICROS_DS_CHECK_FLAG_OVERFLOW : 0);
                        matched_ev = true;
                        break;
                    }
                }
                if (!matched_ev || read_u32(&reply.payload[28]) != exp_a3) {
                    fprintf(
                        stderr,
                        "seed=0x%llx step=%u: CHECK unmatched event or aux3 mismatch (matched=%d aux3=0x%x/0x%x)\n",
                        (unsigned long long)MODEL_SEED,
                        step,
                        (int)matched_ev,
                        read_u32(&reply.payload[28]),
                        exp_a3
                    );
                    return 1;
                }
            }
        } else {
            /* PURGE_OWNER */
            micros_endpoint_t target = peers[(r >> 32) % MODEL_PEER_POOL];
            enum micros_ds_result exp_res = MICROS_DS_RESULT_OK;
            uint32_t removed_entries = 0;
            uint32_t removed_subs = 0;
            uint64_t exp_rev = 0;

            req.type = MICROS_DS_MESSAGE_PURGE_OWNER;
            write_u32(&req.payload[0], MICROS_DS_PROTOCOL_VERSION);
            write_u32(&req.payload[8], target);

            if (micros_ds_handle_message(&sut, &ds_io, &req, &reply) != MICROS_DS_MODEL_OK) {
                return 1;
            }

            if (caller != target && caller != ctrl) {
                exp_res = MICROS_DS_RESULT_ACCESS;
            } else {
                struct ref_subscriber *s = ref_find_sub(&ref, target);
                size_t i;

                if (s != NULL) {
                    removed_subs = (uint32_t)s->sub_count;
                    memset(s, 0, sizeof(*s));
                }
                for (i = 0; i < MICROS_DS_ENTRY_CAPACITY; ++i) {
                    if (ref.entries[i].active && ref.entries[i].owner == target) {
                        bool was_pub = (ref.entries[i].flags & MICROS_DS_FLAG_PUBLIC) != 0;
                        uint32_t etype = ref.entries[i].type;
                        char kcopy[MICROS_DS_KEY_BUFFER_SIZE];
                        uint8_t klen = ref.entries[i].key_length;

                        if (exp_rev == 0) {
                            exp_rev = ref.next_revision++;
                        }
                        memcpy(kcopy, ref.entries[i].key, klen);
                        ref.entries[i].active = false;
                        ++removed_entries;
                        ref_dispatch_change(
                            &ref,
                            &ref_io,
                            kcopy,
                            klen,
                            etype,
                            MICROS_DS_TYPE_NONE,
                            target,
                            was_pub,
                            MICROS_ENDPOINT_NONE,
                            false,
                            false,
                            MICROS_DS_EVENT_UNPUBLISHED,
                            exp_rev
                        );
                    }
                }
            }
            if (
                !compare_reply(
                    step, &reply, exp_res, removed_entries, removed_subs, 0,
                    0, 0, exp_rev, 0, true
                )
            ) {
                return 1;
            }
        }

        if (
            !notify_sets_equal(
                sut_io.notify_log,
                sut_io.notify_count,
                ref_io.notify_log,
                ref_io.notify_count
            )
        ) {
            fprintf(
                stderr,
                "seed=0x%llx step=%u: notify set mismatch (got=%zu expected=%zu)\n",
                (unsigned long long)MODEL_SEED,
                step,
                sut_io.notify_count,
                ref_io.notify_count
            );
            return 1;
        }
        if (micros_ds_validate(&sut) != MICROS_DS_MODEL_OK) {
            fprintf(
                stderr,
                "seed=0x%llx step=%u: DS structural invariant violated\n",
                (unsigned long long)MODEL_SEED,
                step
            );
            return 1;
        }
    }
    return 0;
}
