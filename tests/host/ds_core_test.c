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

struct fake_grant {
    bool active;
    micros_endpoint_t grantor;
    uint32_t permissions;
    uint8_t data[DS_VALUE_SIZE_MAX];
    size_t length;
};

struct fake_io {
    struct fake_grant grants[8];
    micros_endpoint_t notified[64];
    size_t notify_count;
    bool reject_notify;
    bool fail_next_copy;
};

static enum ds_io_result fake_copy(
    void *context,
    enum ds_copy_direction direction,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *local,
    size_t length
)
{
    struct fake_io *io = context;
    struct fake_grant *slot;
    uint32_t needed = direction == DS_COPY_FROM_CALLER
        ? MICROS_GRANT_PERMISSION_READ
        : MICROS_GRANT_PERMISSION_WRITE;

    if (io->fail_next_copy) {
        io->fail_next_copy = false;
        return DS_IO_REJECTED;
    }
    if (grant == 0 || grant > 8) {
        return DS_IO_REJECTED;
    }
    slot = &io->grants[grant - 1];
    if (
        !slot->active
        || slot->grantor != caller
        || (slot->permissions & needed) == 0
        || length > slot->length
    ) {
        return DS_IO_REJECTED;
    }
    if (direction == DS_COPY_FROM_CALLER) {
        memcpy(local, slot->data, length);
    } else {
        memcpy(slot->data, local, length);
    }
    return DS_IO_OK;
}

static enum ds_io_result fake_notify(
    void *context,
    micros_endpoint_t target
)
{
    struct fake_io *io = context;

    if (io->reject_notify) {
        return DS_IO_REJECTED;
    }
    if (io->notify_count < sizeof(io->notified) / sizeof(io->notified[0])) {
        io->notified[io->notify_count++] = target;
    }
    return DS_IO_OK;
}

static micros_grant_t set_grant(
    struct fake_io *io,
    size_t index,
    micros_endpoint_t grantor,
    uint32_t permissions,
    const void *data,
    size_t length
)
{
    struct fake_grant *slot = &io->grants[index];

    memset(slot, 0, sizeof(*slot));
    slot->active = true;
    slot->grantor = grantor;
    slot->permissions = permissions;
    slot->length = length;
    if (data != NULL && length != 0) {
        memcpy(slot->data, data, length);
    }
    return (micros_grant_t)(index + 1);
}

static enum ds_result reply_result(const struct micros_ipc_message *reply)
{
    return (enum ds_result)(int32_t)read_u32(&reply->payload[8]);
}

static bool call_publish(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    const char *key,
    uint32_t type,
    uint32_t flags,
    micros_endpoint_t target_owner,
    uint64_t scalar_value,
    const void *mem_value,
    size_t mem_length,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;
    micros_grant_t kg = set_grant(
        fio,
        0,
        caller,
        MICROS_GRANT_PERMISSION_READ,
        key,
        strlen(key)
    );
    micros_grant_t vg = MICROS_GRANT_NONE;

    if (type == DS_TYPE_MEM && mem_value != NULL) {
        vg = set_grant(
            fio,
            1,
            caller,
            MICROS_GRANT_PERMISSION_READ,
            mem_value,
            mem_length
        );
    }
    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_PUBLISH;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], type);
    write_u32(&req.payload[8], flags);
    write_u32(&req.payload[12], kg);
    write_u32(&req.payload[16], (uint32_t)strlen(key));
    write_u32(&req.payload[20], vg);
    write_u32(&req.payload[24], (uint32_t)mem_length);
    write_u32(&req.payload[28], target_owner);
    write_u64(&req.payload[32], scalar_value);
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_retrieve(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    const char *key,
    size_t value_capacity,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;
    micros_grant_t kg = set_grant(
        fio,
        0,
        caller,
        MICROS_GRANT_PERMISSION_READ,
        key,
        strlen(key)
    );
    micros_grant_t vg = MICROS_GRANT_NONE;

    if (value_capacity != 0) {
        vg = set_grant(
            fio,
            1,
            caller,
            MICROS_GRANT_PERMISSION_WRITE,
            NULL,
            value_capacity
        );
    }
    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_RETRIEVE;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], kg);
    write_u32(&req.payload[12], (uint32_t)strlen(key));
    write_u32(&req.payload[16], vg);
    write_u32(&req.payload[20], (uint32_t)value_capacity);
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_unpublish(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    const char *key,
    uint32_t flags,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;
    micros_grant_t kg = set_grant(
        fio,
        0,
        caller,
        MICROS_GRANT_PERMISSION_READ,
        key,
        strlen(key)
    );

    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_UNPUBLISH;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], flags);
    write_u32(&req.payload[8], kg);
    write_u32(&req.payload[12], (uint32_t)strlen(key));
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_subscribe(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    const char *pattern,
    uint32_t flags,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;
    micros_grant_t pg = set_grant(
        fio,
        0,
        caller,
        MICROS_GRANT_PERMISSION_READ,
        pattern,
        strlen(pattern)
    );

    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_SUBSCRIBE;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[4], flags);
    write_u32(&req.payload[8], pg);
    write_u32(&req.payload[12], (uint32_t)strlen(pattern));
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_unsubscribe(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    uint32_t sub_id,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;

    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_UNSUBSCRIBE;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], sub_id);
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_check(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    size_t key_capacity,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;
    micros_grant_t kg = set_grant(
        fio,
        0,
        caller,
        MICROS_GRANT_PERMISSION_WRITE,
        NULL,
        key_capacity
    );

    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_CHECK;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], kg);
    write_u32(&req.payload[12], (uint32_t)key_capacity);
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static bool call_purge(
    struct micros_ds_state *state,
    struct fake_io *fio,
    micros_endpoint_t caller,
    micros_endpoint_t target_owner,
    struct micros_ipc_message *reply
)
{
    struct micros_ds_io io = {fio, fake_copy, fake_notify};
    struct micros_ipc_message req;

    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = DS_MESSAGE_PURGE_OWNER;
    write_u32(&req.payload[0], DS_PROTOCOL_VERSION);
    write_u32(&req.payload[8], target_owner);
    return ds_handle_message(state, &io, &req, reply)
        == DS_MODEL_OK
        && micros_ds_validate(state) == DS_MODEL_OK;
}

static struct micros_ds_state test_state;
static struct fake_io test_io;

static bool test_types_ownership_and_replace(void)
{
    micros_endpoint_t ds_ep = make_endpoint(6, 1);
    micros_endpoint_t ctrl = make_endpoint(2, 1);
    micros_endpoint_t peer_a = make_endpoint(7, 1);
    micros_endpoint_t peer_b = make_endpoint(8, 1);
    micros_endpoint_t worker_v1 = make_endpoint(9, 1);
    micros_endpoint_t worker_v2 = make_endpoint(9, 2);
    struct micros_ipc_message reply;
    const char *blob = "ramfs-meta-v1";

    memset(&test_io, 0, sizeof(test_io));
    EXPECT_TRUE(
        ds_initialize(&test_state, ds_ep, ds_ep)
            == DS_MODEL_ERROR_ARGUMENT
    );
    EXPECT_TRUE(
        ds_initialize(&test_state, ds_ep, ctrl) == DS_MODEL_OK
        && micros_ds_validate(&test_state) == DS_MODEL_OK
    );

    /* Publish ENDPOINT, U32, U64, MEM */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_a,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
        && read_u64(&reply.payload[32]) == 1
        && read_u32(&reply.payload[24]) == peer_a
    );
    /* Duplicate without OVERWRITE fails with EXISTS */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_a,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_EXISTS
    );
    /* Non-owner OVERWRITE and REPLACE_OWNER fail with ACCESS */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_b,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC | DS_FLAG_OVERWRITE,
            MICROS_ENDPOINT_NONE,
            worker_v2,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_ACCESS
    );
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_b,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC | DS_FLAG_REPLACE_OWNER,
            worker_v2,
            worker_v2,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_ACCESS
    );

    /* MEM publish + TOO_BIG probe + full retrieve */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_a,
            "service.meta",
            DS_TYPE_MEM,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            0,
            blob,
            strlen(blob),
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, peer_b, "service.meta", 4, &reply)
        && reply_result(&reply) == DS_RESULT_TOO_BIG
        && read_u32(&reply.payload[20]) == strlen(blob)
    );
    EXPECT_TRUE(
        call_retrieve(
            &test_state,
            &test_io,
            peer_b,
            "service.meta",
            DS_VALUE_SIZE_MAX,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[20]) == strlen(blob)
        && memcmp(test_io.grants[1].data, blob, strlen(blob)) == 0
    );

    /* Private U64 entry visible only to owner and controller */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_a,
            "private.secret",
            DS_TYPE_U64,
            0,
            MICROS_ENDPOINT_NONE,
            UINT64_C(0x1122334455667788),
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, peer_b, "private.secret", 0, &reply)
        && reply_result(&reply) == DS_RESULT_ACCESS
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, peer_a, "private.secret", 0, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u64(&reply.payload[40]) == UINT64_C(0x1122334455667788)
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, ctrl, "private.secret", 0, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u64(&reply.payload[40]) == UINT64_C(0x1122334455667788)
    );

    /* Controller REPLACE_OWNER atomically swaps endpoint & owner */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            ctrl,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC | DS_FLAG_REPLACE_OWNER,
            worker_v2,
            worker_v2,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[24]) == worker_v2
        && read_u64(&reply.payload[32]) > 1
    );
    /* Old owner can no longer overwrite replaced key */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer_a,
            "service.worker",
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC | DS_FLAG_OVERWRITE,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_ACCESS
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, peer_b, "service.worker", 0, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u64(&reply.payload[40]) == worker_v2
        && read_u32(&reply.payload[24]) == worker_v2
    );
    return true;
}

static bool test_subscriptions_coalescing_overflow_and_purge(void)
{
    micros_endpoint_t ds_ep = make_endpoint(6, 1);
    micros_endpoint_t ctrl = make_endpoint(2, 1);
    micros_endpoint_t pub_g1 = make_endpoint(7, 1);
    micros_endpoint_t pub_g2 = make_endpoint(7, 2);
    micros_endpoint_t sub = make_endpoint(8, 1);
    struct micros_ipc_message reply;
    uint32_t sub_id;
    size_t i;

    memset(&test_io, 0, sizeof(test_io));
    EXPECT_TRUE(
        ds_initialize(&test_state, ds_ep, ctrl) == DS_MODEL_OK
    );

    /* Publish one key before subscribing with SUB_INITIAL */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            pub_g1,
            "service.tty",
            DS_TYPE_U32,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            42,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_subscribe(
            &test_state,
            &test_io,
            sub,
            "service.*",
            DS_SUB_INITIAL | DS_SUB_NOTIFY,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[16]) == 1
    );
    sub_id = read_u32(&reply.payload[12]);

    /* Duplicate pattern rejected */
    EXPECT_TRUE(
        call_subscribe(
            &test_state,
            &test_io,
            sub,
            "service.*",
            DS_SUB_NOTIFY,
            &reply
        ) && reply_result(&reply) == DS_RESULT_EXISTS
    );

    /* Undersized CHECK buffer fails atomically without dropping head event */
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, 3, &reply)
        && reply_result(&reply) == DS_RESULT_TOO_BIG
        && read_u32(&reply.payload[20]) == strlen("service.tty")
    );
    /* Grant failure on CHECK also leaves head event queued */
    test_io.fail_next_copy = true;
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_GRANT
    );
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[12]) == DS_EVENT_PUBLISHED
        && memcmp(test_io.grants[0].data, "service.tty", 11) == 0
        && read_u32(&reply.payload[28]) == 0
    );
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_EMPTY
    );

    /* Multiple updates coalesce into one event and one notify */
    test_io.notify_count = 0;
    for (i = 0; i < 5; ++i) {
        EXPECT_TRUE(
            call_publish(
                &test_state,
                &test_io,
                pub_g1,
                "service.tty",
                DS_TYPE_U32,
                DS_FLAG_PUBLIC | DS_FLAG_OVERWRITE,
                MICROS_ENDPOINT_NONE,
                100 + i,
                NULL,
                0,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
        );
    }
    EXPECT_TRUE(test_io.notify_count == 1 && test_io.notified[0] == sub);
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[12]) == DS_EVENT_UPDATED
        && read_u32(&reply.payload[28]) == 0
    );

    /* Same-slot different generation: purging gen1 preserves gen2 */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            pub_g2,
            "service.keep",
            DS_TYPE_U32,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            7,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_purge(&test_state, &test_io, ctrl, pub_g1, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[12]) == 1
    );
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && read_u32(&reply.payload[12]) == DS_EVENT_UNPUBLISHED
        && memcmp(test_io.grants[0].data, "service.tty", 11) == 0
    );
    EXPECT_TRUE(
        call_retrieve(&test_state, &test_io, sub, "service.keep", 0, &reply)
        && reply_result(&reply) == DS_RESULT_OK
    );

    /* Overflow flag when > 32 distinct keys change without CHECK */
    for (i = 0; i < DS_SUBSCRIBER_EVENT_CAPACITY + 2; ++i) {
        char key[32];

        snprintf(key, sizeof(key), "service.k%zu", i);
        EXPECT_TRUE(
            call_publish(
                &test_state,
                &test_io,
                pub_g2,
                key,
                DS_TYPE_U32,
                DS_FLAG_PUBLIC,
                MICROS_ENDPOINT_NONE,
                (uint64_t)i,
                NULL,
                0,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
        );
    }
    EXPECT_TRUE(
        call_check(&test_state, &test_io, sub, DS_KEY_BUFFER_SIZE, &reply)
        && reply_result(&reply) == DS_RESULT_OK
        && (read_u32(&reply.payload[28]) & DS_CHECK_FLAG_OVERFLOW) != 0
    );

    /* Unsubscribe & stale handle rejection */
    EXPECT_TRUE(
        call_unsubscribe(&test_state, &test_io, sub, sub_id, &reply)
        && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_unsubscribe(&test_state, &test_io, sub, sub_id, &reply)
        && reply_result(&reply) == DS_RESULT_NOT_FOUND
    );
    return true;
}

static bool test_protocol_errors_and_capacity(void)
{
    micros_endpoint_t ds_ep = make_endpoint(6, 1);
    micros_endpoint_t ctrl = make_endpoint(2, 1);
    micros_endpoint_t peer = make_endpoint(7, 1);
    struct micros_ds_io io = {&test_io, fake_copy, fake_notify};
    struct micros_ipc_message req;
    struct micros_ipc_message reply;
    size_t i;

    memset(&test_io, 0, sizeof(test_io));
    EXPECT_TRUE(
        ds_initialize(&test_state, ds_ep, ctrl) == DS_MODEL_OK
    );

    /* Bad type, bad version, non-canonical caller, self caller */
    memset(&req, 0, sizeof(req));
    req.source = peer;
    req.type = UINT32_C(0x0006ffff);
    EXPECT_TRUE(
        ds_handle_message(&test_state, &io, &req, &reply)
            == DS_MODEL_OK
        && reply_result(&reply) == DS_RESULT_BAD_TYPE
    );
    req.type = DS_MESSAGE_RETRIEVE;
    write_u32(&req.payload[0], 99);
    EXPECT_TRUE(
        ds_handle_message(&test_state, &io, &req, &reply)
            == DS_MODEL_OK
        && reply_result(&reply) == DS_RESULT_BAD_VERSION
    );
    req.source = ds_ep;
    EXPECT_TRUE(
        ds_handle_message(&test_state, &io, &req, &reply)
            == DS_MODEL_OK
        && reply_result(&reply) == DS_RESULT_CALLER
    );

    /* Invalid key chars and invalid wildcard position */
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer,
            "bad/key",
            DS_TYPE_U32,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            1,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_MALFORMED
    );
    EXPECT_TRUE(
        call_subscribe(
            &test_state,
            &test_io,
            peer,
            "a*b",
            DS_SUB_NOTIFY,
            &reply
        ) && reply_result(&reply) == DS_RESULT_MALFORMED
    );

    /* Fill 64 entries -> 65th fails NO_SPACE -> unpublish frees immediately */
    for (i = 0; i < DS_ENTRY_CAPACITY; ++i) {
        char key[32];

        snprintf(key, sizeof(key), "entry.%zu", i);
        EXPECT_TRUE(
            call_publish(
                &test_state,
                &test_io,
                peer,
                key,
                DS_TYPE_U32,
                DS_FLAG_PUBLIC,
                MICROS_ENDPOINT_NONE,
                (uint64_t)i,
                NULL,
                0,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
        );
    }
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer,
            "entry.overflow",
            DS_TYPE_U32,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            0,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_NO_SPACE
    );
    EXPECT_TRUE(
        call_unpublish(&test_state, &test_io, peer, "entry.0", 0, &reply)
        && reply_result(&reply) == DS_RESULT_OK
    );
    EXPECT_TRUE(
        call_publish(
            &test_state,
            &test_io,
            peer,
            "entry.reused",
            DS_TYPE_U32,
            DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            99,
            NULL,
            0,
            &reply
        ) && reply_result(&reply) == DS_RESULT_OK
    );

    /* SUB_INITIAL queue overflow on >32 matching keys */
    {
        micros_endpoint_t ovf_sub = make_endpoint(11, 1);

        EXPECT_TRUE(
            call_subscribe(
                &test_state,
                &test_io,
                ovf_sub,
                "entry.*",
                DS_SUB_INITIAL,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
            && read_u32(&reply.payload[16]) == DS_SUBSCRIBER_EVENT_CAPACITY
        );
        EXPECT_TRUE(
            call_check(&test_state, &test_io, ovf_sub, DS_KEY_BUFFER_SIZE, &reply)
            && reply_result(&reply) == DS_RESULT_OK
            && (read_u32(&reply.payload[28]) & DS_CHECK_FLAG_OVERFLOW) != 0
        );
        EXPECT_TRUE(
            call_purge(&test_state, &test_io, ctrl, ovf_sub, &reply)
            && reply_result(&reply) == DS_RESULT_OK
        );
    }

    /* Per-client subscription capacity (8 max, 9th fails NO_SPACE) + reuse */
    {
        micros_endpoint_t sub_cap = make_endpoint(12, 1);
        uint32_t first_id = 0;

        for (i = 0; i < DS_SUBSCRIPTIONS_PER_CLIENT; ++i) {
            char pat[32];

            snprintf(pat, sizeof(pat), "p%zu.*", i);
            EXPECT_TRUE(
                call_subscribe(
                    &test_state,
                    &test_io,
                    sub_cap,
                    pat,
                    DS_SUB_NOTIFY,
                    &reply
                ) && reply_result(&reply) == DS_RESULT_OK
            );
            if (i == 0) {
                first_id = read_u32(&reply.payload[12]);
            }
        }
        EXPECT_TRUE(
            call_subscribe(
                &test_state,
                &test_io,
                sub_cap,
                "p8.*",
                DS_SUB_NOTIFY,
                &reply
            ) && reply_result(&reply) == DS_RESULT_NO_SPACE
        );
        EXPECT_TRUE(
            call_unsubscribe(&test_state, &test_io, sub_cap, first_id, &reply)
            && reply_result(&reply) == DS_RESULT_OK
        );
        EXPECT_TRUE(
            call_subscribe(
                &test_state,
                &test_io,
                sub_cap,
                "p8.*",
                DS_SUB_NOTIFY,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
        );
        EXPECT_TRUE(
            call_purge(&test_state, &test_io, ctrl, sub_cap, &reply)
            && reply_result(&reply) == DS_RESULT_OK
            && read_u32(&reply.payload[16]) == DS_SUBSCRIPTIONS_PER_CLIENT
        );
    }

    /* Subscriber table capacity (16 max, 17th fails NO_SPACE) + reuse */
    {
        for (i = 0; i < DS_SUBSCRIBER_CAPACITY; ++i) {
            micros_endpoint_t s_ep = make_endpoint((uint16_t)(16 + i), 1);

            EXPECT_TRUE(
                call_subscribe(
                    &test_state,
                    &test_io,
                    s_ep,
                    "cap.*",
                    DS_SUB_NOTIFY,
                    &reply
                ) && reply_result(&reply) == DS_RESULT_OK
            );
        }
        EXPECT_TRUE(
            call_subscribe(
                &test_state,
                &test_io,
                make_endpoint(40, 1),
                "cap.*",
                DS_SUB_NOTIFY,
                &reply
            ) && reply_result(&reply) == DS_RESULT_NO_SPACE
        );
        EXPECT_TRUE(
            call_purge(&test_state, &test_io, ctrl, make_endpoint(16, 1), &reply)
            && reply_result(&reply) == DS_RESULT_OK
            && read_u32(&reply.payload[16]) == 1
        );
        EXPECT_TRUE(
            call_subscribe(
                &test_state,
                &test_io,
                make_endpoint(40, 1),
                "cap.*",
                DS_SUB_NOTIFY,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
        );
    }

    /* Regression: PUBLIC -> PRIVATE update with type change must NOT leak new private type */
    {
        micros_endpoint_t pub = make_endpoint(41, 1);
        micros_endpoint_t watcher = make_endpoint(42, 1);
        const char *secret_blob = "hidden";

        EXPECT_TRUE(
            ds_initialize(&test_state, ds_ep, ctrl) == DS_MODEL_OK
            && call_subscribe(
                &test_state,
                &test_io,
                watcher,
                "vis.key",
                DS_SUB_NOTIFY,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
            && call_publish(
                &test_state,
                &test_io,
                pub,
                "vis.key",
                DS_TYPE_ENDPOINT,
                DS_FLAG_PUBLIC,
                MICROS_ENDPOINT_NONE,
                pub,
                NULL,
                0,
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
            && call_check(&test_state, &test_io, watcher, DS_KEY_BUFFER_SIZE, &reply)
            && reply_result(&reply) == DS_RESULT_OK
            && read_u32(&reply.payload[12]) == DS_EVENT_PUBLISHED
            && read_u32(&reply.payload[16]) == DS_TYPE_ENDPOINT
            /* Flip PUBLIC ENDPOINT -> PRIVATE MEM */
            && call_publish(
                &test_state,
                &test_io,
                pub,
                "vis.key",
                DS_TYPE_MEM,
                DS_FLAG_OVERWRITE,
                MICROS_ENDPOINT_NONE,
                0,
                secret_blob,
                strlen(secret_blob),
                &reply
            ) && reply_result(&reply) == DS_RESULT_OK
            && call_check(&test_state, &test_io, watcher, DS_KEY_BUFFER_SIZE, &reply)
            && reply_result(&reply) == DS_RESULT_OK
            && read_u32(&reply.payload[12]) == DS_EVENT_UNPUBLISHED
            && read_u32(&reply.payload[16]) == DS_TYPE_ENDPOINT
        );
    }
    return true;
}

int main(void)
{
    if (
        !test_types_ownership_and_replace()
        || !test_subscriptions_coalescing_overflow_and_purge()
        || !test_protocol_errors_and_capacity()
    ) {
        return 1;
    }
    return 0;
}
