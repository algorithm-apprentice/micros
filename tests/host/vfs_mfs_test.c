#include "servers/vfs/vfs_mfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "micros/mfs.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static const micros_endpoint_t endpoint = 0x2006;
static const uint64_t root = UINT64_C(0x0000000900000000);
static uint8_t *component;
static size_t component_size;
static size_t grants;
static size_t calls;
static bool fail_second;
static bool exhaust_second_grant;
static bool bad_root_stat;
static uint32_t expected_permission = MICROS_GRANT_PERMISSION_READ;

static enum micros_vfs_backend_grant_result grant_create(
    void *context, micros_endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, micros_grant_t *grant
)
{
    (void)context;
    CHECK(grants == 0 && grantee == endpoint && direction == expected_permission);
    if (exhaust_second_grant && calls == 1) {
        return MICROS_VFS_BACKEND_GRANT_CAPACITY;
    }
    component = data;
    component_size = length;
    *grant = (micros_grant_t)++grants;
    return MICROS_VFS_BACKEND_GRANT_OK;
}

static enum micros_vfs_backend_status grant_revoke(void *context, micros_grant_t grant)
{
    (void)context;
    CHECK(grants == 1 && grant == 1);
    --grants;
    return MICROS_VFS_BACKEND_OK;
}

static void store32(uint8_t *bytes, uint32_t value)
{
    memcpy(bytes, &value, sizeof(value));
}

static uint32_t load32(const uint8_t *bytes)
{
    uint32_t value;

    memcpy(&value, bytes, sizeof(value));
    return value;
}

static void result_message(
    struct micros_ipc_message *message, enum micros_mfs_result result
)
{
    uint32_t request_type = message->type;

    *message = (struct micros_ipc_message){.source = endpoint, .type = MICROS_MFS_MESSAGE_RESULT};
    store32(message->payload, MICROS_MFS_PROTOCOL_VERSION);
    store32(message->payload + 4, request_type);
    store32(message->payload + 8, (uint32_t)(int32_t)result);
}

static micros_runtime_result_t exchange_lookup(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    uint32_t type = message->type;
    uint32_t node = load32(message->payload + 8);
    uint32_t generation = load32(message->payload + 12);
    enum micros_mfs_result answer = MICROS_MFS_RESULT_OK;
    uint32_t result_node = 0;
    uint32_t mode = 0;

    CHECK(peer == endpoint);
    CHECK(load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    switch (++calls) {
    case 1:
        CHECK(type == MICROS_MFS_MESSAGE_LOOKUP && node == 1 && generation == 9);
        CHECK(load32(message->payload + 16) == 1 && load32(message->payload + 20) == 3);
        CHECK(component_size == 3 && memcmp(component, "etc", 3) == 0);
        result_node = 2;
        mode = MICROS_MFS_MODE_DIRECTORY | 0755;
        break;
    case 2:
        if (exhaust_second_grant) {
            CHECK(type == MICROS_MFS_MESSAGE_PUTNODE && node == 2 && generation == 9 && grants == 0);
            break;
        }
        CHECK(type == MICROS_MFS_MESSAGE_LOOKUP && node == 2 && generation == 9);
        CHECK(load32(message->payload + 16) == 1);
        CHECK(component_size == 4 && memcmp(component, "motd", 4) == 0);
        if (fail_second) {
            answer = MICROS_MFS_RESULT_NOT_FOUND;
        } else {
            result_node = 3;
            mode = MICROS_MFS_MODE_REGULAR | 0444;
        }
        break;
    case 3:
        CHECK(type == MICROS_MFS_MESSAGE_PUTNODE && node == 2 && generation == 9 && grants == 0);
        break;
    default:
        CHECK(false);
    }
    result_message(message, answer);
    if (result_node != 0) {
        store32(message->payload + 12, result_node);
        store32(message->payload + 16, 9);
        store32(message->payload + 20, mode);
        if (result_node == 2) {
            store32(message->payload + 24, MICROS_MFS_BLOCK_SIZE);
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

static const struct micros_vfs_io io = {
    .backend_grant_create = grant_create,
    .backend_grant_revoke = grant_revoke,
};

static void test_lookup(void)
{
    static const uint8_t path[] = "/../etc//motd";
    const struct micros_vfs_mfs mount = {
        .io = &io, .exchange = exchange_lookup, .endpoint = endpoint,
    };
    const struct micros_vfs_ramfs_request lookup = {
        .operation = MICROS_VFS_RAMFS_LOOKUP, .start = root, .root = root,
        .length = sizeof(path), .path = path,
    };
    struct micros_vfs_ramfs_response reply;

    CHECK(micros_vfs_mfs_call(&mount, &lookup, &reply) == MICROS_VFS_BACKEND_OK);
    CHECK(reply.result == MICROS_RAMFS_RESULT_OK && reply.node == root + 2 && calls == 3 && grants == 0);
    calls = 0;
    fail_second = true;
    CHECK(micros_vfs_mfs_call(&mount, &lookup, &reply) == MICROS_VFS_BACKEND_OK);
    CHECK(reply.result == MICROS_RAMFS_RESULT_NOT_FOUND && reply.node == 0 && calls == 3 && grants == 0);

    /* The second lookup was never sent; its parent reference still needs release. */
    calls = 0;
    exhaust_second_grant = true;
    CHECK(micros_vfs_mfs_call(&mount, &lookup, &reply) == MICROS_VFS_BACKEND_OK);
    CHECK(reply.result == MICROS_RAMFS_RESULT_NO_SPACE && reply.node == 0 && calls == 2 && grants == 0);
    exhaust_second_grant = false;
}

static micros_runtime_result_t exchange_mount(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    CHECK(peer == endpoint && load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    if (++calls == 1) {
        CHECK(message->type == MICROS_MFS_MESSAGE_MOUNT && grants == 0);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, MICROS_MFS_ROOT_INODE);
        store32(message->payload + 16, 9);
        store32(message->payload + 40, 1);
    } else {
        struct micros_mfs_stat stat = {
            .ino = MICROS_MFS_ROOT_INODE, .generation = 9,
            .mode = MICROS_MFS_MODE_DIRECTORY | 0750, .nlink = 2,
            .size = MICROS_MFS_BLOCK_SIZE, .blocks = 8,
        };

        CHECK(calls == 2 && message->type == MICROS_MFS_MESSAGE_STAT && grants == 1);
        CHECK(load32(message->payload + 8) == stat.ino && load32(message->payload + 12) == stat.generation);
        CHECK(load32(message->payload + 16) == 1 && load32(message->payload + 20) == sizeof(stat));
        CHECK(component_size == sizeof(stat));
        if (bad_root_stat) {
            stat.reserved[0] = 1;
        }
        memcpy(component, &stat, sizeof(stat));
        result_message(message, MICROS_MFS_RESULT_OK);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static void test_mount(void)
{
    const struct micros_vfs_mfs mount = {
        .io = &io, .exchange = exchange_mount, .endpoint = endpoint,
    };
    const struct micros_vfs_ramfs_request request = {.operation = MICROS_VFS_RAMFS_MOUNT};
    struct micros_vfs_ramfs_response reply;

    expected_permission = MICROS_GRANT_PERMISSION_WRITE;
    calls = 0;
    CHECK(micros_vfs_mfs_call(&mount, &request, &reply) == MICROS_VFS_BACKEND_OK);
    CHECK(reply.result == MICROS_RAMFS_RESULT_OK && reply.node == root);
    CHECK(reply.mode == (MICROS_MFS_MODE_DIRECTORY | 0750) && reply.file_size == 0);
    CHECK(calls == 2 && grants == 0);

    calls = 0;
    bad_root_stat = true;
    CHECK(micros_vfs_mfs_call(&mount, &request, &reply) == MICROS_VFS_BACKEND_INVARIANT);
    CHECK(calls == 2 && grants == 0);
}

int main(void)
{
    test_lookup();
    test_mount();
    return EXIT_SUCCESS;
}
