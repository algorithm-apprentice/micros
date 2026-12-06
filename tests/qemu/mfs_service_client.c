#include "micros/mfs.h"
#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/mfs_service_protocol.h"

_Noreturn void micros_mfs_service_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static struct ds_test_client ds_client;
static volatile uint64_t data_witness = MICROS_MFS_MAGIC;
static micros_endpoint_t mfs;

struct node {
    uint32_t ino;
    uint32_t generation;
};

static const struct node volume;
static const uint64_t file_offset = (uint64_t)MICROS_MFS_DIRECT_BLOCKS * MICROS_MFS_BLOCK_SIZE - 3;
static const uint8_t expected_data[] = {2, 3, 5, 7, 11, 13, 17};

#define REQUIRE(condition, step) do { \
    if (!(condition)) { \
        micros_mfs_service_test_report(MICROS_MFS_TEST_FAILURE, (step)); \
    } \
} while (0)

static struct micros_ipc_message make_request(uint32_t type, struct node node)
{
    struct micros_ipc_message request = {.type = type};

    ds_test_write_u32(request.payload, MICROS_MFS_PROTOCOL_VERSION);
    ds_test_write_u32(request.payload + 8, node.ino);
    ds_test_write_u32(request.payload + 12, node.generation);
    return request;
}

static bool call(struct micros_ipc_message *request, enum micros_mfs_result expected)
{
    uint32_t type = request->type;

    return micros_runtime_call(mfs, request) == MICROS_SYSCALL_ABI_OK
        && request->source == mfs && request->type == MICROS_MFS_MESSAGE_RESULT
        && request->reply_token == 0
        && ds_test_read_u32(request->payload) == MICROS_MFS_PROTOCOL_VERSION
        && ds_test_read_u32(request->payload + 4) == type
        && (int32_t)ds_test_read_u32(request->payload + 8) == (int32_t)expected;
}

static struct node node_reply(const struct micros_ipc_message *reply)
{
    return (struct node){ds_test_read_u32(reply->payload + 12), ds_test_read_u32(reply->payload + 16)};
}

static bool call_with_grant(
    struct micros_ipc_message *request, size_t offset, uintptr_t data, size_t length,
    uint32_t permission, enum micros_mfs_result expected
)
{
    micros_grant_t grant;
    bool ok;

    if (micros_runtime_grant_create(mfs, data, length, permission, &grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    ds_test_write_u32(request->payload + offset, grant);
    ok = call(request, expected);
    return micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK && ok;
}

static bool name_call(
    uint32_t type, struct node dir, const char *name, enum micros_mfs_result result,
    struct node *node_out
)
{
    struct micros_ipc_message request = make_request(type, dir);
    size_t length = ds_test_strlen(name);

    ds_test_write_u32(request.payload + 20, (uint32_t)length);
    if (type == MICROS_MFS_MESSAGE_CREATE || type == MICROS_MFS_MESSAGE_MKDIR) {
        ds_test_write_u32(request.payload + 4, 0750);
        ds_test_write_u32(request.payload + 24, 42);
        ds_test_write_u32(request.payload + 28, 43);
        ds_test_write_u64(request.payload + 32, 123);
    }
    if (!call_with_grant(&request, 16, (uintptr_t)name, length, MICROS_GRANT_PERMISSION_READ, result)) {
        return false;
    }
    if (node_out != NULL) {
        *node_out = node_reply(&request);
    }
    return true;
}

static bool transfer(uint32_t type, struct node file, uint64_t offset, uintptr_t buffer, uint32_t length)
{
    struct micros_ipc_message request = make_request(type, file);
    uint32_t permission = type == MICROS_MFS_MESSAGE_WRITE
        ? MICROS_GRANT_PERMISSION_READ : MICROS_GRANT_PERMISSION_WRITE;

    ds_test_write_u64(request.payload + 16, offset);
    ds_test_write_u32(request.payload + 24, length);
    ds_test_write_u64(request.payload + 32, 456);
    return call_with_grant(&request, 28, buffer, length, permission, MICROS_MFS_RESULT_OK)
        && ds_test_read_u32(request.payload + 12) == length;
}

static bool rename_file(struct node old_dir, struct node new_dir)
{
    static const char old_name[] = "original";
    static const char new_name[] = "saved";
    struct micros_ipc_message request = make_request(MICROS_MFS_MESSAGE_RENAME, old_dir);
    micros_grant_t old_grant;
    bool ok;

    if (micros_runtime_grant_create(mfs, (uintptr_t)old_name, sizeof(old_name) - 1,
                                   MICROS_GRANT_PERMISSION_READ, &old_grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    ds_test_write_u32(request.payload + 16, old_grant);
    ds_test_write_u32(request.payload + 20, sizeof(old_name) - 1);
    ds_test_write_u32(request.payload + 24, new_dir.ino);
    ds_test_write_u32(request.payload + 28, new_dir.generation);
    ds_test_write_u32(request.payload + 36, sizeof(new_name) - 1);
    ds_test_write_u64(request.payload + 40, 789);
    ok = call_with_grant(&request, 32, (uintptr_t)new_name, sizeof(new_name) - 1,
                         MICROS_GRANT_PERMISSION_READ, MICROS_MFS_RESULT_OK);
    return micros_runtime_grant_revoke(old_grant) == MICROS_SYSCALL_ABI_OK && ok;
}

static bool simple(uint32_t type, struct node node, enum micros_mfs_result expected)
{
    struct micros_ipc_message request = make_request(type, node);

    return call(&request, expected);
}

static _Noreturn void write_then_cut(void)
{
    struct micros_ipc_message request = make_request(MICROS_MFS_MESSAGE_MOUNT, volume);
    struct node root;
    struct node dir;
    struct node file;
    struct node orphan;

    REQUIRE(simple(MICROS_MFS_MESSAGE_MKFS, volume, MICROS_MFS_RESULT_OK), 11);
    REQUIRE(call(&request, MICROS_MFS_RESULT_OK) && ds_test_read_u32(request.payload + 20) == 0, 12);
    root = node_reply(&request);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_MKDIR, root, "archive", MICROS_MFS_RESULT_OK, &dir), 13);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_CREATE, root, "original", MICROS_MFS_RESULT_OK, &file), 14);
    REQUIRE(transfer(MICROS_MFS_MESSAGE_WRITE, file, file_offset, (uintptr_t)expected_data, sizeof(expected_data)), 15);
    REQUIRE(rename_file(root, dir), 16);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_CREATE, root, "temporary", MICROS_MFS_RESULT_OK, &orphan), 17);
    REQUIRE(transfer(MICROS_MFS_MESSAGE_WRITE, orphan, 0, (uintptr_t)expected_data, sizeof(expected_data)), 18);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_UNLINK, root, "temporary", MICROS_MFS_RESULT_OK, NULL), 19);
    REQUIRE(simple(MICROS_MFS_MESSAGE_FSYNC, file, MICROS_MFS_RESULT_OK), 20);
    REQUIRE(simple(MICROS_MFS_MESSAGE_UNMOUNT, volume, MICROS_MFS_RESULT_BUSY), 21);
    micros_mfs_service_test_report(MICROS_MFS_TEST_DIRTY, 0);
}

static _Noreturn void verify_recovery(struct micros_ipc_message *mount_reply)
{
    struct node root = node_reply(mount_reply);
    struct node dir;
    struct node file;
    uint8_t actual[sizeof(expected_data) + 2];
    struct micros_mfs_stat stat;
    struct micros_ipc_message request;

    REQUIRE(ds_test_read_u32(mount_reply->payload + 20) == MICROS_MFS_MOUNT_FLAG_RECOVERED
        && ds_test_read_u64(mount_reply->payload + 24) == 1
        && ds_test_read_u64(mount_reply->payload + 32) == 1, 31);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_LOOKUP, root, "original", MICROS_MFS_RESULT_NOT_FOUND, NULL), 32);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_LOOKUP, root, "temporary", MICROS_MFS_RESULT_NOT_FOUND, NULL), 33);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_LOOKUP, root, "archive", MICROS_MFS_RESULT_OK, &dir), 34);
    REQUIRE(name_call(MICROS_MFS_MESSAGE_LOOKUP, dir, "saved", MICROS_MFS_RESULT_OK, &file), 35);
    REQUIRE(transfer(MICROS_MFS_MESSAGE_READ, file, file_offset - 2, (uintptr_t)actual, sizeof(actual)), 36);
    REQUIRE(actual[0] == 0 && actual[1] == 0
        && ds_test_bytes_equal(actual + 2, expected_data, sizeof(expected_data)), 37);
    request = make_request(MICROS_MFS_MESSAGE_STAT, file);
    ds_test_write_u32(request.payload + 20, sizeof(stat));
    REQUIRE(call_with_grant(&request, 16, (uintptr_t)&stat, sizeof(stat), MICROS_GRANT_PERMISSION_WRITE,
                            MICROS_MFS_RESULT_OK), 38);
    REQUIRE(stat.uid == 42 && stat.gid == 43 && stat.ctime == 789 && stat.mtime == 456
        && stat.mode == (MICROS_MFS_MODE_REGULAR | 0750) && stat.nlink == 1, 39);
    REQUIRE(simple(MICROS_MFS_MESSAGE_PUTNODE, file, MICROS_MFS_RESULT_OK)
        && simple(MICROS_MFS_MESSAGE_PUTNODE, dir, MICROS_MFS_RESULT_OK), 40);
    REQUIRE(simple(MICROS_MFS_MESSAGE_UNMOUNT, volume, MICROS_MFS_RESULT_OK), 41);
    request = make_request(MICROS_MFS_MESSAGE_MOUNT, volume);
    REQUIRE(call(&request, MICROS_MFS_RESULT_OK) && ds_test_read_u32(request.payload + 20) == 0, 42);
    REQUIRE(simple(MICROS_MFS_MESSAGE_UNMOUNT, volume, MICROS_MFS_RESULT_OK), 43);
    micros_mfs_service_test_report(MICROS_MFS_TEST_CLEAN, 0);
}

void micros_service_main(void)
{
    struct ds_test_reply discovery;
    struct micros_ipc_message request;

    REQUIRE(data_witness == MICROS_MFS_MAGIC
        && micros_bootstrap_service_config.service_count == MICROS_MFS_TEST_SERVICE_COUNT
        && ds_test_send_ready(MICROS_MFS_TEST_CLIENT), 1);
    do {
        REQUIRE(micros_runtime_receive(MICROS_ENDPOINT_ANY, &request) == MICROS_SYSCALL_ABI_OK, 2);
    } while (request.type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || (ds_test_read_u64(request.payload) & MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED) == 0);
    ds_client.ds_endpoint = micros_bootstrap_service_config.services[MICROS_MFS_TEST_DS - 1].endpoint;
    mfs = micros_bootstrap_service_config.services[MICROS_MFS_TEST_MFS - 1].endpoint;
    REQUIRE(ds_test_retrieve(&ds_client, "service.mfs", 0, &discovery)
        && discovery.result == MICROS_DS_RESULT_OK && discovery.scalar_value == mfs
        && discovery.owner == mfs, 3);
    request = make_request(MICROS_MFS_MESSAGE_MOUNT, volume);
    if (call(&request, MICROS_MFS_RESULT_OK)) {
        verify_recovery(&request);
    }
    REQUIRE(request.type == MICROS_MFS_MESSAGE_RESULT && request.source == mfs
        && (int32_t)ds_test_read_u32(request.payload + 8) == MICROS_MFS_RESULT_NOT_FOUND, 4);
    write_then_cut();
}
