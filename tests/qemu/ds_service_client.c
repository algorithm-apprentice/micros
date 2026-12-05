#include "tests/qemu/ds_service_client.h"

extern volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

void ds_test_clear(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t i;

    for (i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

void ds_test_copy(void *dst, const void *src, size_t size)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    size_t i;

    for (i = 0; i < size; ++i) {
        d[i] = s[i];
    }
}

bool ds_test_bytes_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

bool ds_test_bytes_zero(const uint8_t *bytes, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

size_t ds_test_strlen(const char *text)
{
    size_t n = 0;

    while (text[n] != '\0') {
        ++n;
    }
    return n;
}

uint32_t ds_test_read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

uint64_t ds_test_read_u64(const uint8_t *bytes)
{
    return (uint64_t)ds_test_read_u32(bytes)
        | ((uint64_t)ds_test_read_u32(bytes + 4) << 32);
}

void ds_test_write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

void ds_test_write_u64(uint8_t *bytes, uint64_t value)
{
    ds_test_write_u32(bytes, (uint32_t)value);
    ds_test_write_u32(bytes + 4, (uint32_t)(value >> 32));
}

bool ds_test_send_ready(uint32_t expected_service_id)
{
    struct micros_ipc_message message;

    ds_test_clear(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    ds_test_write_u32(&message.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    ds_test_write_u32(&message.payload[4], expected_service_id);
    ds_test_write_u32(&message.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    ds_test_write_u32(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && ds_test_read_u32(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && ds_test_read_u32(&message.payload[4]) == expected_service_id
        && ds_test_read_u32(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && ds_test_read_u32(&message.payload[12]) == 0
        && ds_test_read_u32(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && ds_test_bytes_zero(&message.payload[20], sizeof(message.payload) - 20);
}

static bool decode_ds_reply(
    micros_endpoint_t ds_endpoint,
    uint32_t expected_request_type,
    const struct micros_ipc_message *msg,
    struct ds_test_reply *reply
)
{
    if (
        msg->source != ds_endpoint
        || msg->type != MICROS_DS_MESSAGE_RESULT
        || msg->reply_token != 0
        || ds_test_read_u32(&msg->payload[0]) != MICROS_DS_PROTOCOL_VERSION
        || ds_test_read_u32(&msg->payload[4]) != expected_request_type
    ) {
        return false;
    }
    reply->result = (enum micros_ds_result)(int32_t)ds_test_read_u32(&msg->payload[8]);
    reply->aux0 = ds_test_read_u32(&msg->payload[12]);
    reply->aux1 = ds_test_read_u32(&msg->payload[16]);
    reply->aux2 = ds_test_read_u32(&msg->payload[20]);
    reply->owner = ds_test_read_u32(&msg->payload[24]);
    reply->aux3 = ds_test_read_u32(&msg->payload[28]);
    reply->revision = ds_test_read_u64(&msg->payload[32]);
    reply->scalar_value = ds_test_read_u64(&msg->payload[40]);
    return true;
}

bool ds_test_publish(
    struct ds_test_client *client,
    const char *key,
    uint32_t entry_type,
    uint32_t flags,
    micros_endpoint_t target_owner,
    uint64_t scalar_value,
    const uint8_t *mem_value,
    size_t mem_length,
    struct ds_test_reply *reply
)
{
    size_t key_len = ds_test_strlen(key);
    micros_grant_t kg = MICROS_GRANT_NONE;
    micros_grant_t vg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(client->key_page, sizeof(client->key_page));
    ds_test_copy(client->key_page, key, key_len);
    if (
        micros_runtime_grant_create(
            client->ds_endpoint,
            (uintptr_t)client->key_page,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &kg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    if (entry_type == MICROS_DS_TYPE_MEM) {
        ds_test_clear(client->value_page, sizeof(client->value_page));
        ds_test_copy(client->value_page, mem_value, mem_length);
        if (
            micros_runtime_grant_create(
                client->ds_endpoint,
                (uintptr_t)client->value_page,
                mem_length,
                MICROS_GRANT_PERMISSION_READ,
                &vg
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_grant_revoke(kg);
            return false;
        }
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_PUBLISH;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[4], entry_type);
    ds_test_write_u32(&msg.payload[8], flags);
    ds_test_write_u32(&msg.payload[12], kg);
    ds_test_write_u32(&msg.payload[16], (uint32_t)key_len);
    ds_test_write_u32(&msg.payload[20], vg);
    ds_test_write_u32(&msg.payload[24], (uint32_t)mem_length);
    ds_test_write_u32(&msg.payload[28], target_owner);
    ds_test_write_u64(&msg.payload[32], scalar_value);

    ok = micros_runtime_call(client->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_PUBLISH,
            &msg,
            reply
        );
    if (vg != MICROS_GRANT_NONE) {
        if (micros_runtime_grant_revoke(vg) != MICROS_SYSCALL_ABI_OK) {
            ok = false;
        }
    }
    if (micros_runtime_grant_revoke(kg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

bool ds_test_retrieve(
    struct ds_test_client *client,
    const char *key,
    size_t value_capacity,
    struct ds_test_reply *reply
)
{
    size_t key_len = ds_test_strlen(key);
    micros_grant_t kg = MICROS_GRANT_NONE;
    micros_grant_t vg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(client->key_page, sizeof(client->key_page));
    ds_test_copy(client->key_page, key, key_len);
    if (
        micros_runtime_grant_create(
            client->ds_endpoint,
            (uintptr_t)client->key_page,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &kg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    if (value_capacity != 0) {
        ds_test_clear(client->value_page, sizeof(client->value_page));
        if (
            micros_runtime_grant_create(
                client->ds_endpoint,
                (uintptr_t)client->value_page,
                value_capacity,
                MICROS_GRANT_PERMISSION_WRITE,
                &vg
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_grant_revoke(kg);
            return false;
        }
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_RETRIEVE;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], kg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)key_len);
    ds_test_write_u32(&msg.payload[16], vg);
    ds_test_write_u32(&msg.payload[20], (uint32_t)value_capacity);

    ok = micros_runtime_call(client->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_RETRIEVE,
            &msg,
            reply
        );
    if (vg != MICROS_GRANT_NONE) {
        if (micros_runtime_grant_revoke(vg) != MICROS_SYSCALL_ABI_OK) {
            ok = false;
        }
    }
    if (micros_runtime_grant_revoke(kg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

bool ds_test_unpublish(
    struct ds_test_client *client,
    const char *key,
    uint32_t flags,
    struct ds_test_reply *reply
)
{
    size_t key_len = ds_test_strlen(key);
    micros_grant_t kg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(client->key_page, sizeof(client->key_page));
    ds_test_copy(client->key_page, key, key_len);
    if (
        micros_runtime_grant_create(
            client->ds_endpoint,
            (uintptr_t)client->key_page,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &kg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_UNPUBLISH;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[4], flags);
    ds_test_write_u32(&msg.payload[8], kg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)key_len);

    ok = micros_runtime_call(client->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_UNPUBLISH,
            &msg,
            reply
        );
    if (micros_runtime_grant_revoke(kg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

bool ds_test_subscribe(
    struct ds_test_client *client,
    const char *pattern,
    uint32_t flags,
    struct ds_test_reply *reply
)
{
    size_t pat_len = ds_test_strlen(pattern);
    micros_grant_t pg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(client->key_page, sizeof(client->key_page));
    ds_test_copy(client->key_page, pattern, pat_len);
    if (
        micros_runtime_grant_create(
            client->ds_endpoint,
            (uintptr_t)client->key_page,
            pat_len,
            MICROS_GRANT_PERMISSION_READ,
            &pg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_SUBSCRIBE;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[4], flags);
    ds_test_write_u32(&msg.payload[8], pg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)pat_len);

    ok = micros_runtime_call(client->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_SUBSCRIBE,
            &msg,
            reply
        );
    if (micros_runtime_grant_revoke(pg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

bool ds_test_unsubscribe(
    struct ds_test_client *client,
    uint32_t subscription_id,
    struct ds_test_reply *reply
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_UNSUBSCRIBE;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], subscription_id);

    return micros_runtime_call(client->ds_endpoint, &msg)
            == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_UNSUBSCRIBE,
            &msg,
            reply
        );
}

bool ds_test_check(
    struct ds_test_client *client,
    size_t key_capacity,
    struct ds_test_reply *reply
)
{
    micros_grant_t kg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(client->key_page, sizeof(client->key_page));
    if (
        micros_runtime_grant_create(
            client->ds_endpoint,
            (uintptr_t)client->key_page,
            key_capacity,
            MICROS_GRANT_PERMISSION_WRITE,
            &kg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_CHECK;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], kg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)key_capacity);

    ok = micros_runtime_call(client->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_CHECK,
            &msg,
            reply
        );
    if (micros_runtime_grant_revoke(kg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

bool ds_test_purge_owner(
    struct ds_test_client *client,
    micros_endpoint_t target_owner,
    struct ds_test_reply *reply
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_PURGE_OWNER;
    ds_test_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], target_owner);

    return micros_runtime_call(client->ds_endpoint, &msg)
            == MICROS_SYSCALL_ABI_OK
        && decode_ds_reply(
            client->ds_endpoint,
            MICROS_DS_MESSAGE_PURGE_OWNER,
            &msg,
            reply
        );
}

bool ds_test_wait_notify(struct ds_test_client *client)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg)
            != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return msg.source == client->ds_endpoint
        && msg.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        && msg.reply_token == 0
        && ds_test_read_u64(&msg.payload[0]) == MICROS_DS_NOTIFY_EVENT
        && ds_test_bytes_zero(&msg.payload[8], sizeof(msg.payload) - 8);
}
