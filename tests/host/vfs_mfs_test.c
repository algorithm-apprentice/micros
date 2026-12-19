#include "servers/vfs/vfs_mfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/vm/vm_file_protocol.h"
#include "micros/mfs.h"
#include "micros/runtime.h"
#include "servers/vfs/vfs_file.h"
#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_service_core.h"
#include "tests/host/mfs_test.h"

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
static struct micros_mfs_stat *stat_target;
static struct micros_vfs_state state;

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

static uint64_t load64(const uint8_t *bytes)
{
    uint64_t value;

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

static micros_runtime_result_t exchange_symlink(micros_endpoint_t peer, struct micros_ipc_message *message)
{
    CHECK(peer == endpoint && load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    CHECK(load32(message->payload + 12) == 9);
    ++calls;
    if (message->type == MICROS_MFS_MESSAGE_LOOKUP) {
        CHECK(grants == 1 && load32(message->payload + 16) == 1);
        if (load32(message->payload + 8) == 1 && component_size == 4
            && memcmp(component, "link", 4) == 0) {
            result_message(message, MICROS_MFS_RESULT_OK);
            store32(message->payload + 12, 3);
            store32(message->payload + 16, 9);
            store32(message->payload + 20, MICROS_MFS_MODE_SYMLINK | 0777);
            store32(message->payload + 24, 5);
        } else if (load32(message->payload + 8) == 1 && component_size == 4
                   && memcmp(component, "file", 4) == 0) {
            result_message(message, MICROS_MFS_RESULT_OK);
            store32(message->payload + 12, 4);
            store32(message->payload + 16, 9);
            store32(message->payload + 20, MICROS_MFS_MODE_REGULAR | 0644);
            store32(message->payload + 24, 12);
        } else {
            result_message(message, MICROS_MFS_RESULT_NOT_FOUND);
        }
    } else if (message->type == MICROS_MFS_MESSAGE_READLINK) {
        CHECK(grants == 1 && load32(message->payload + 8) == 3);
        const uint8_t target[] = "/file";
        uint32_t cap = load32(message->payload + 20);
        uint32_t n = cap < 5 ? cap : 5;
        memcpy(component, target, n);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, n);
    } else if (message->type == MICROS_MFS_MESSAGE_PUTNODE) {
        CHECK(grants == 0);
        uint32_t ino = load32(message->payload + 8);
        CHECK(ino == 3 || ino == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
    } else {
        CHECK(false);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_vfs_backend_grant_result flex_grant_create(
    void *context, micros_endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, micros_grant_t *grant
)
{
    (void)context;
    CHECK(grantee == endpoint && grants == 0
          && (direction == MICROS_GRANT_PERMISSION_READ || direction == MICROS_GRANT_PERMISSION_WRITE));
    component = data;
    component_size = length;
    grants = 1;
    *grant = 1;
    return MICROS_VFS_BACKEND_GRANT_OK;
}

static enum micros_vfs_backend_status test_filesystem_call(
    void *context, const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *reply
)
{
    const struct micros_vfs_io flex_io = {
        .backend_grant_create = flex_grant_create,
        .backend_grant_revoke = grant_revoke,
    };
    const struct micros_vfs_mfs mount = {
        .io = &flex_io,
        .exchange = request->operation == MICROS_VFS_RAMFS_MOUNT ? exchange_mount : exchange_symlink,
        .endpoint = endpoint,
    };

    (void)context;
    return micros_vfs_mfs_call(&mount, request, reply);
}

static uint8_t readlink_out[16];

static enum micros_vfs_client_result copy_test_path(
    void *context, enum micros_vfs_client_direction direction, micros_endpoint_t caller,
    micros_grant_t grant, uint64_t offset, uint8_t *page, size_t size
)
{
    (void)caller;
    CHECK(grant == 1 && offset == 0);
    if (direction == MICROS_VFS_CLIENT_FROM_APPLICATION) {
        memcpy(page, context, size);
    } else {
        CHECK(size <= sizeof(readlink_out));
        memcpy(readlink_out, page, size);
    }
    return MICROS_VFS_CLIENT_OK;
}

static void test_symlink_policy(void)
{
    static const struct {
        uint32_t type;
        uint32_t flags;
        uint32_t req_flags;
        uint32_t count;
        enum micros_vfs_result result;
        char path[16];
    } cases[] = {
        {MICROS_VFS_MESSAGE_OPEN, MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE,
         0, 0, MICROS_VFS_RESULT_EXISTS, "/link"},
        {MICROS_VFS_MESSAGE_OPEN, MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NOFOLLOW,
         0, 0, MICROS_VFS_RESULT_LOOP, "/link"},
        {MICROS_VFS_MESSAGE_MKDIR, 0, 0, 0, MICROS_VFS_RESULT_EXISTS, "/link"},
        {MICROS_VFS_MESSAGE_MKDIR, 0, 0, 0, MICROS_VFS_RESULT_NOT_DIRECTORY, "/link/"},
        {MICROS_VFS_MESSAGE_STAT, 0, MICROS_VFS_STAT_NOFOLLOW, 0, MICROS_VFS_RESULT_OK, "/link"},
        {MICROS_VFS_MESSAGE_STAT, 0, 0, 0, MICROS_VFS_RESULT_OK, "/link"},
        {MICROS_VFS_MESSAGE_READLINK, 0, 0, 16, MICROS_VFS_RESULT_OK, "/link"},
        {MICROS_VFS_MESSAGE_OPEN, MICROS_VFS_OPEN_READ, 0, 0, MICROS_VFS_RESULT_OK, "/link"},
        {MICROS_VFS_MESSAGE_OPEN, MICROS_VFS_OPEN_READ, 0, 0, MICROS_VFS_RESULT_NOT_DIRECTORY, "/link/leaf"},
    };
    const micros_endpoint_t application = UINT32_C(0x1007);
    enum micros_vfs_trusted_result attached;
    struct micros_vfs_io backend = io;

    backend.backend_grant_create = flex_grant_create;
    backend.ramfs_call = test_filesystem_call;
    backend.client_copy = copy_test_path;
    CHECK(micros_vfs_state_initialize(&state, 0x1005, 0x1001, 0x1002, endpoint, 0x1003)
        == MICROS_VFS_CORE_OK);
    state.mfs_root = true;
    calls = 0;
    bad_root_stat = false;
    CHECK(micros_vfs_mount(&state, &backend) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&state, application, 0, &attached) == MICROS_VFS_CORE_OK
        && attached == MICROS_VFS_TRUSTED_OK);
    for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        char path[sizeof(cases[index].path)];
        struct micros_vfs_result_action action;
        const struct micros_vfs_request request = {
            .type = cases[index].type, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = application, .reply_token = 1, .grant = 1,
            .path_length = (uint32_t)strlen(cases[index].path) + 1,
            .open_flags = cases[index].flags,
            .flags = cases[index].req_flags,
            .count = cases[index].count,
        };

        memcpy(path, cases[index].path, sizeof(path));
        backend.context = path;
        calls = 0;
        CHECK(micros_vfs_handle_request(&state, &request, &backend, &action) == MICROS_VFS_CORE_OK);
        CHECK(action.active && action.result == cases[index].result);
        if (cases[index].type == MICROS_VFS_MESSAGE_STAT && cases[index].req_flags == MICROS_VFS_STAT_NOFOLLOW) {
            CHECK(action.mode == (MICROS_MFS_MODE_SYMLINK | 0777) && action.transferred_count == 5);
        } else if (cases[index].type == MICROS_VFS_MESSAGE_STAT) {
            CHECK(action.mode == (MICROS_MFS_MODE_REGULAR | 0644) && action.transferred_count == 12);
        } else if (cases[index].type == MICROS_VFS_MESSAGE_READLINK) {
            CHECK(action.transferred_count == 5 && memcmp(readlink_out, "/file", 5) == 0);
        } else if (cases[index].type == MICROS_VFS_MESSAGE_OPEN && cases[index].result == MICROS_VFS_RESULT_OK) {
            const struct micros_vfs_request close_req = {
                .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = application, .reply_token = 2, .descriptor = action.descriptor,
            };
            CHECK(action.descriptor >= 3 && action.mode == (MICROS_MFS_MODE_REGULAR | 0644));
            CHECK(micros_vfs_handle_request(&state, &close_req, &backend, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);
        } else {
            CHECK(action.descriptor == 0);
        }
        CHECK(grants == 0 && micros_vfs_state_validate(&state) == MICROS_VFS_CORE_OK);
    }
}

static micros_runtime_result_t exchange_mutations(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    uint32_t type = message->type;

    CHECK(peer == endpoint && load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    switch (++calls) {
    case 1:
        CHECK(type == MICROS_MFS_MESSAGE_MKFIFO
              && load32(message->payload + 4) == 0640U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 5);
        store32(message->payload + 16, 2);
        store32(message->payload + 20, MICROS_MFS_MODE_FIFO | 0640U);
        return MICROS_SYSCALL_ABI_OK;
    case 2:
        CHECK(type == MICROS_MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 3:
        CHECK(type == MICROS_MFS_MESSAGE_LINK
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 16) == 5 && load32(message->payload + 20) == 2
              && load32(message->payload + 28) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 4:
        CHECK(type == MICROS_MFS_MESSAGE_RENAME
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 24) == 1 && load32(message->payload + 28) == 9
              && load32(message->payload + 36) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 5:
        CHECK(type == MICROS_MFS_MESSAGE_TRUNCATE
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 128 && load32(message->payload + 20) == 0);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 6:
        CHECK(type == MICROS_MFS_MESSAGE_FSYNC
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 24, 7); /* commit_seq returned in value[0] */
        return MICROS_SYSCALL_ABI_OK;
    case 7:
        CHECK(type == MICROS_MFS_MESSAGE_UNLINK
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 8:
        CHECK(type == MICROS_MFS_MESSAGE_RMDIR
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 3);
        result_message(message, MICROS_MFS_RESULT_NOT_EMPTY);
        return MICROS_SYSCALL_ABI_OK;
    case 9:
        CHECK(type == MICROS_MFS_MESSAGE_GETDENTS
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MICROS_MFS_RESULT_NOT_FOUND);
        return MICROS_SYSCALL_ABI_OK;
    case 10:
        CHECK(type == MICROS_MFS_MESSAGE_CREATE
              && load32(message->payload + 4) == 0640U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 24) == 1000
              && load32(message->payload + 28) == 2000);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 6);
        store32(message->payload + 16, 3);
        store32(message->payload + 20, MICROS_MFS_MODE_REGULAR | 0640U);
        store32(message->payload + 32, 1000);
        store32(message->payload + 36, 2000);
        return MICROS_SYSCALL_ABI_OK;
    case 11:
        CHECK(type == MICROS_MFS_MESSAGE_SETATTR
              && load32(message->payload + 4) == (MICROS_MFS_SETATTR_MODE | MICROS_MFS_SETATTR_UID)
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 04755U
              && load32(message->payload + 20) == 1000
              && load32(message->payload + 24) == 0);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 12:
        CHECK(type == MICROS_MFS_MESSAGE_SYMLINK
              && load32(message->payload + 4) == 0
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 28) == 7
              && load32(message->payload + 32) == 1000
              && load32(message->payload + 36) == 2000);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 7);
        store32(message->payload + 16, 4);
        store32(message->payload + 20, MICROS_MFS_MODE_SYMLINK | 0777U);
        store32(message->payload + 24, 7);
        store32(message->payload + 32, 1000);
        store32(message->payload + 36, 2000);
        return MICROS_SYSCALL_ABI_OK;
    case 13:
        CHECK(type == MICROS_MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 7 && load32(message->payload + 12) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 14:
        CHECK(type == MICROS_MFS_MESSAGE_READLINK
              && load32(message->payload + 8) == 7 && load32(message->payload + 12) == 4
              && load32(message->payload + 16) == 1 && load32(message->payload + 20) == 16);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 7);
        return MICROS_SYSCALL_ABI_OK;
    case 15:
        CHECK(type == MICROS_MFS_MESSAGE_MKSOCK
              && load32(message->payload + 4) == 0750U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 8);
        store32(message->payload + 16, 5);
        store32(message->payload + 20, MICROS_MFS_MODE_SOCKET | 0750U);
        return MICROS_SYSCALL_ABI_OK;
    case 16:
        CHECK(type == MICROS_MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 8 && load32(message->payload + 12) == 5);
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 17:
        CHECK(type == MICROS_MFS_MESSAGE_STATVFS);
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, MICROS_MFS_BLOCK_SIZE);
        store32(message->payload + 16, MICROS_MFS_NAME_MAX);
        store32(message->payload + 20, MICROS_MFS_FSID);
        store32(message->payload + 24, 200U);
        store32(message->payload + 28, 150U);
        store32(message->payload + 32, 127U);
        store32(message->payload + 36, 120U);
        return MICROS_SYSCALL_ABI_OK;
    case 18:
        CHECK(type == MICROS_MFS_MESSAGE_SETATTR
              && load32(message->payload + 4)
                  == (MICROS_MFS_SETATTR_ATIME | MICROS_MFS_SETATTR_MTIME | MICROS_MFS_SETATTR_CTIME)
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load64(message->payload + 16) == UINT64_C(1700000007000000333)
              && load32(message->payload + 24) == 0
              && load64(message->payload + 32) == UINT64_C(1700000005000000111)
              && load64(message->payload + 40) == UINT64_C(1700000006000000222));
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    case 19: {
        struct micros_mfs_stat info = {
            .ino = 5, .generation = 2, .mode = MICROS_MFS_MODE_REGULAR | 0640U, .nlink = 3,
            .uid = 1000, .gid = 2000, .size = 128, .blocks = 8,
            .atime = UINT64_C(1700000005000000111),
            .mtime = UINT64_C(1700000006000000222),
            .ctime = UINT64_C(1700000007000000333),
        };
        CHECK(type == MICROS_MFS_MESSAGE_STAT
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 1 && load32(message->payload + 20) == sizeof(info)
              && stat_target != NULL);
        memcpy(stat_target, &info, sizeof(info));
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    }
    default:
        CHECK(false);
        return MICROS_SYSCALL_ABI_STATE;
    }
}

static enum micros_vfs_backend_grant_result multi_grant_create(
    void *context, micros_endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, micros_grant_t *grant
)
{
    (void)context;
    (void)length;
    CHECK(grantee == endpoint
          && (direction == MICROS_GRANT_PERMISSION_READ
              || direction == MICROS_GRANT_PERMISSION_WRITE));
    if (direction == MICROS_GRANT_PERMISSION_WRITE) {
        stat_target = (struct micros_mfs_stat *)data;
    }
    *grant = (micros_grant_t)++grants;
    return MICROS_VFS_BACKEND_GRANT_OK;
}

static enum micros_vfs_backend_status multi_grant_revoke(void *context, micros_grant_t grant)
{
    (void)context;
    CHECK(grants > 0 && grant != 0);
    --grants;
    return MICROS_VFS_BACKEND_OK;
}

static void test_mfs_mutations_and_fifo(void)
{
    const struct micros_vfs_io multi_io = {
        .backend_grant_create = multi_grant_create,
        .backend_grant_revoke = multi_grant_revoke,
    };
    const struct micros_vfs_mfs mount = {
        .endpoint = endpoint, .io = &multi_io, .exchange = exchange_mutations,
    };
    struct micros_vfs_ramfs_response reply = {0};
    const uint64_t node5 = (UINT64_C(2) << 32) | 4U;
    static const uint8_t rename_names[] = "oldn\0newn";

    calls = 0;
    grants = 0;
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_MKFIFO, .node = root,
            .mode = MICROS_RAMFS_MODE_FIFO | 0640U, .grant = 1, .length = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && reply.node == 0);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_LINK, .node = root, .start = node5,
            .grant = 1, .length = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_RENAME, .start = root, .root = root,
            .path = rename_names, .length = 5, .count = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && grants == 0);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_TRUNCATE, .node = node5, .file_offset = 128,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && reply.file_size == 128);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_FSYNC, .node = node5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_UNLINK, .node = root, .grant = 1, .length = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_RMDIR, .node = root, .grant = 1, .length = 4,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_NOT_EMPTY);
    }
    {
        /* Unlinked open MFS directory returns NOT_FOUND -> empty EOF rather than invariant error. */
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_GETDENTS, .node = node5, .cursor = 0,
            .grant = 1, .count = MICROS_MFS_DIRENT_SIZE,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK
              && reply.count == 0 && reply.position == MICROS_MFS_DIRECTORY_SLOTS_MAX);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_CREATE, .node = root,
            .mode = MICROS_RAMFS_MODE_REGULAR | 0640U, .uid = 1000, .gid = 2000,
            .grant = 1, .length = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK
              && reply.node == ((UINT64_C(3) << 32) | 5U)
              && reply.mode == (MICROS_MFS_MODE_REGULAR | 0640U)
              && reply.position == (UINT64_C(1000) | (UINT64_C(2000) << 32)));
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_SETATTR, .node = node5,
            .attr_mask = MICROS_RAMFS_SETATTR_MODE | MICROS_RAMFS_SETATTR_UID,
            .mode = 04755U, .uid = 1000, .gid = 0,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK
              && reply.node == node5 && reply.mode == 0 && reply.position == 0);
    }
    {
        static const uint8_t sym_bytes[] = "sym1\0/target";
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_SYMLINK, .node = root,
            .path = sym_bytes, .length = 5, .count = 7, .uid = 1000, .gid = 2000,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && reply.node == 0 && grants == 0);
    }
    {
        const uint64_t node7 = (UINT64_C(4) << 32) | 6U;
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_READLINK, .node = node7,
            .grant = 1, .count = 16,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && reply.count == 7);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_MKSOCK, .node = root,
            .mode = MICROS_RAMFS_MODE_SOCKET | 0750U, .grant = 1, .length = 5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK && reply.node == 0);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_STATVFS,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK
              && (uint32_t)reply.node == MICROS_MFS_BLOCK_SIZE
              && (uint32_t)(reply.node >> 32) == 200U
              && (uint32_t)reply.file_size == 150U
              && (uint32_t)(reply.file_size >> 32) == 150U
              && (uint32_t)reply.position == 127U
              && (uint32_t)(reply.position >> 32) == 120U
              && reply.count == MICROS_MFS_NAME_MAX
              && reply.mode == MICROS_MFS_FSID);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_SETATTR, .node = node5,
            .attr_mask = MICROS_RAMFS_SETATTR_ATIME | MICROS_RAMFS_SETATTR_MTIME
                | MICROS_RAMFS_SETATTR_CTIME,
            .atime_ns = UINT64_C(1700000005000000111),
            .mtime_ns = UINT64_C(1700000006000000222),
            .ctime_ns = UINT64_C(1700000007000000333),
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK);
    }
    {
        const struct micros_vfs_ramfs_request req = {
            .operation = MICROS_VFS_RAMFS_STAT_META, .node = node5,
        };
        CHECK(micros_vfs_mfs_call(&mount, &req, &reply) == MICROS_VFS_BACKEND_OK
              && reply.result == MICROS_RAMFS_RESULT_OK
              && reply.node == UINT64_C(1700000005000000111)
              && reply.file_size == UINT64_C(1700000006000000222)
              && reply.position == UINT64_C(1700000007000000333)
              && reply.count == 3U
              && reply.mode == (MICROS_MFS_MODE_REGULAR | 0640U));
    }
    CHECK(calls == 19 && grants == 0);
    {
        /* Component lengths in (MICROS_MFS_NAME_MAX, MICROS_VFS_NAME_MAX] map cleanly to RANGE. */
        static const uint8_t long_rename[MICROS_VFS_NAME_MAX + 8] = {0};
        const struct micros_vfs_ramfs_request over_mfs[] = {
            {.operation = MICROS_VFS_RAMFS_CREATE, .node = root, .mode = MICROS_RAMFS_MODE_REGULAR | 0600U,
             .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_MKDIR, .node = root, .mode = MICROS_RAMFS_MODE_DIRECTORY | 0755U,
             .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_MKFIFO, .node = root, .mode = MICROS_RAMFS_MODE_FIFO | 0640U,
             .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_MKSOCK, .node = root, .mode = MICROS_RAMFS_MODE_SOCKET | 0750U,
             .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_UNLINK, .node = root, .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_RMDIR, .node = root, .grant = 1, .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_LINK, .node = root, .start = node5, .grant = 1,
             .length = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_RENAME, .start = root, .root = root, .path = long_rename,
             .length = MICROS_MFS_NAME_MAX + 2, .count = 5},
            {.operation = MICROS_VFS_RAMFS_RENAME, .start = root, .root = root, .path = long_rename,
             .length = 5, .count = MICROS_MFS_NAME_MAX + 2},
            {.operation = MICROS_VFS_RAMFS_SYMLINK, .node = root, .path = long_rename,
             .length = MICROS_MFS_NAME_MAX + 2, .count = 4},
        };
        const struct micros_vfs_ramfs_request over_vfs = {
            .operation = MICROS_VFS_RAMFS_UNLINK, .node = root, .grant = 1,
            .length = MICROS_VFS_NAME_MAX + 2,
        };

        for (size_t i = 0; i < sizeof(over_mfs) / sizeof(over_mfs[0]); ++i) {
            CHECK(micros_vfs_mfs_call(&mount, &over_mfs[i], &reply) == MICROS_VFS_BACKEND_OK
                  && reply.result == MICROS_RAMFS_RESULT_RANGE);
        }
        CHECK(micros_vfs_mfs_call(&mount, &over_vfs, &reply) == MICROS_VFS_BACKEND_INVARIANT);
        CHECK(calls == 19 && grants == 0);
    }
}

static unsigned vm_file_calls;
static enum micros_vm_file_result vm_file_last_complete_result;

micros_runtime_result_t micros_runtime_call(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    struct micros_vm_file_request decoded;

    CHECK(peer == (micros_endpoint_t)0x30001U);
    message->reply_token = 1;
    CHECK(micros_vm_file_decode_request(message, &decoded));
    ++vm_file_calls;
    if (decoded.command == MICROS_VM_FILE_PREPARE) {
        micros_vm_file_encode_result(message, decoded.command, decoded.serial, MICROS_VM_FILE_OK);
    } else if (decoded.command == MICROS_VM_FILE_COMPLETE) {
        vm_file_last_complete_result = decoded.result;
        CHECK(decoded.result == MICROS_VM_FILE_IO && decoded.grant == 0);
        micros_vm_file_encode_result(message, decoded.command, decoded.serial, MICROS_VM_FILE_IO);
    } else {
        CHECK(false);
    }
    message->source = peer;
    message->reply_token = 0;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_vfs_backend_status fsync_err_ramfs(
    void *context, const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    const enum micros_ramfs_result *injected = context;

    CHECK(request->operation == MICROS_VFS_RAMFS_FSYNC);
    *response = (struct micros_vfs_ramfs_response){.result = *injected};
    return MICROS_VFS_BACKEND_OK;
}

static void test_fsync_errors_and_map_file_truncate(void)
{
    static struct micros_vfs_state state;
    struct micros_vfs_file_pending pending = {0};
    struct micros_vfs_result_action action;
    struct micros_vfs_service_reply_action svc_action;
    uint8_t page[MICROS_VM_FILE_PAGE_SIZE] = {0};
    enum micros_ramfs_result injected;
    struct micros_vfs_io mount_backend = io;
    struct micros_vfs_io fsync_io = {.context = &injected, .ramfs_call = fsync_err_ramfs};
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    const micros_endpoint_t vm_ep = (micros_endpoint_t)0x30001U;
    const uint64_t reg_node = (UINT64_C(2) << 32) | 4U;

    mount_backend.ramfs_call = test_filesystem_call;
    CHECK(micros_vfs_state_initialize(&state, 0x10001U, vm_ep, 0x20001U, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    state.mfs_root = true;
    expected_permission = MICROS_GRANT_PERMISSION_WRITE;
    calls = 0;
    bad_root_stat = false;
    CHECK(micros_vfs_mount(&state, &mount_backend) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&state, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);
    state.vnodes[1] = (struct micros_vfs_vnode){
        .state = MICROS_VFS_VNODE_ACTIVE, .node = reg_node, .mode = MICROS_RAMFS_MODE_REGULAR | 0644U,
        .local_reference_count = 1, .backend_reference_count = 1, .size = 8192,
    };
    vfs_vnode_hash_insert(&state, 1);
    state.open_files[3] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE, .kind = MICROS_VFS_OBJECT_RAMFS,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    state.processes[app & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)].descriptors[3] = 4;
    CHECK(micros_vfs_state_validate(&state) == MICROS_VFS_CORE_OK);

    /* Finding 2: fsync propagates recoverable NO_SPACE and RANGE cleanly without trapping VFS. */
    injected = MICROS_RAMFS_RESULT_NO_SPACE;
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_FSYNC, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 1, .descriptor = 3,
        };
        CHECK(micros_vfs_handle_request(&state, &req, &fsync_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_NO_SPACE);
    }
    injected = MICROS_RAMFS_RESULT_RANGE;
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_FSYNC, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2, .descriptor = 3,
        };
        CHECK(micros_vfs_handle_request(&state, &req, &fsync_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_RANGE);
    }

    /* Finding 3: truncating a file below pending.file_offset before VM notify completes with IO. */
    vm_file_calls = 0;
    vm_file_last_complete_result = MICROS_VM_FILE_OK;
    {
        struct micros_ipc_message map_msg = {
            .source = app, .type = MICROS_VFS_MESSAGE_MAP_FILE, .reply_token = 3,
        };
        store32(map_msg.payload, MICROS_VFS_PROTOCOL_VERSION);
        store32(map_msg.payload + 8, 3);
        store32(map_msg.payload + 16, 4096);
        store32(map_msg.payload + 20, 0);
        CHECK(micros_vfs_file_handle(&state, &pending, &fsync_io, page, &map_msg, &svc_action)
              && !svc_action.active && pending.open_file == 4 && pending.file_offset == 4096);
    }
    /* Simulate concurrent truncate lowering vnode size below 4096 before VM notifies VFS. */
    state.vnodes[1].size = 1024;
    {
        struct micros_ipc_message notify = {
            .source = vm_ep, .type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION,
            .payload = {MICROS_VM_FILE_NOTIFY_VFS},
        };
        CHECK(micros_vfs_file_handle(&state, &pending, &fsync_io, page, &notify, &svc_action)
              && svc_action.active && svc_action.reply_token == 3
              && (int32_t)load32(svc_action.message.payload + 8) == MICROS_VFS_RESULT_IO
              && pending.open_file == 0 && vm_file_calls == 2
              && vm_file_last_complete_result == MICROS_VM_FILE_IO);
    }
}

static unsigned quiesce_putnodes;
static unsigned quiesce_fsyncs;
static unsigned quiesce_unmounts;
static bool quiesce_fail_unmount_busy;

static micros_runtime_result_t exchange_quiesce(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    uint32_t type = message->type;

    CHECK(peer == endpoint && load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    if (type == MICROS_MFS_MESSAGE_FSYNC) {
        CHECK(load32(message->payload + 8) == 0 && load32(message->payload + 12) == 0);
        ++quiesce_fsyncs;
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    }
    if (type == MICROS_MFS_MESSAGE_PUTNODE) {
        ++quiesce_putnodes;
        result_message(message, MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    }
    if (type == MICROS_MFS_MESSAGE_UNMOUNT) {
        CHECK(load32(message->payload + 8) == 0 && load32(message->payload + 12) == 0);
        ++quiesce_unmounts;
        result_message(message, quiesce_fail_unmount_busy ? MICROS_MFS_RESULT_BUSY : MICROS_MFS_RESULT_OK);
        return MICROS_SYSCALL_ABI_OK;
    }
    CHECK(false);
    return MICROS_SYSCALL_ABI_STATE;
}

static enum micros_vfs_backend_status quiesce_mfs_ramfs(
    void *context, const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    const struct micros_vfs_mfs *mount = context;

    return micros_vfs_mfs_call(mount, request, response);
}

static struct micros_mfs_state real_mfs_state;
static struct mfs_test_disk real_mfs_disk;
static struct micros_mfs_backend real_mfs_backend;
static uint8_t real_client_buf[512];
static size_t real_client_len;
static unsigned real_tty_drain_calls;

static enum micros_vfs_client_result real_client_validate(
    void *context, micros_endpoint_t source, micros_grant_t grant,
    size_t offset, size_t length, uint32_t permission
)
{
    (void)context;
    (void)source;
    (void)grant;
    (void)offset;
    (void)length;
    (void)permission;
    return MICROS_VFS_CLIENT_OK;
}

static enum micros_vfs_backend_status real_async_reply(
    void *context, const struct micros_vfs_result_action *action
)
{
    (void)context;
    (void)action;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status real_tty_call(
    void *context, const struct micros_vfs_tty_request *request,
    struct micros_vfs_tty_response *response
)
{
    struct micros_ipc_message wire = {0};

    (void)context;
    CHECK(request != NULL && response != NULL && request->operation == MICROS_VFS_TTY_DRAIN);
    /* Proves QUIESCE builds a wire-valid TTY_DRAIN request (nonzero request_id). */
    CHECK(micros_vfs_service_build_tty_call(request, &wire) == MICROS_VFS_SERVICE_OK);
    ++real_tty_drain_calls;
    *response = (struct micros_vfs_tty_response){
        .result = real_tty_drain_calls < 3 ? MICROS_TTY_RESULT_AGAIN : MICROS_TTY_RESULT_OK,
    };
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_grant_result real_grant_create(
    void *context, micros_endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, micros_grant_t *grant
)
{
    (void)context;
    CHECK(grantee == endpoint);
    for (uint32_t g = 1; g < 4; ++g) {
        if (real_mfs_disk.grants[g].bytes == NULL) {
            real_mfs_disk.grants[g] = (struct mfs_test_grant){data, length, direction};
            *grant = g;
            return MICROS_VFS_BACKEND_GRANT_OK;
        }
    }
    return MICROS_VFS_BACKEND_GRANT_CAPACITY;
}

static enum micros_vfs_backend_status real_grant_revoke(void *context, micros_grant_t grant)
{
    (void)context;
    CHECK(grant >= 1 && grant < 4 && real_mfs_disk.grants[grant].bytes != NULL);
    real_mfs_disk.grants[grant] = (struct mfs_test_grant){0};
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_client_result real_client_copy(
    void *context, enum micros_vfs_client_direction direction, micros_endpoint_t source,
    micros_grant_t grant, size_t offset, uint8_t *bytes, size_t length
)
{
    (void)context;
    (void)source;
    (void)grant;
    CHECK(offset + length <= sizeof(real_client_buf));
    if (direction == MICROS_VFS_CLIENT_FROM_APPLICATION) {
        memcpy(bytes, real_client_buf + offset, length);
    } else {
        memcpy(real_client_buf + offset, bytes, length);
        real_client_len = offset + length;
    }
    return MICROS_VFS_CLIENT_OK;
}

static micros_runtime_result_t real_mfs_exchange(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    struct micros_ipc_message reply;

    CHECK(peer == endpoint);
    message->source = MFS_TEST_CLIENT;
    micros_mfs_handle_request(&real_mfs_state, &real_mfs_backend, message, &reply);
    reply.source = endpoint;
    *message = reply;
    return MICROS_SYSCALL_ABI_OK;
}

static void test_mfs_sync_and_quiesce_unmount(void)
{
    static struct micros_vfs_state vstate;
    struct micros_vfs_io mount_backend = io;
    struct micros_vfs_mfs mount = {.endpoint = endpoint, .io = &io, .exchange = exchange_quiesce};
    struct micros_vfs_io quiesce_io = {.context = &mount, .ramfs_call = quiesce_mfs_ramfs};
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action cact;
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t pm_ep = (micros_endpoint_t)0x20001U;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    const micros_endpoint_t app2 = (micros_endpoint_t)0x60002U;
    const size_t app_slot = app & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    const size_t app2_slot = app2 & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    const uint64_t reg_node = (UINT64_C(2) << 32) | 4U;

    /* 1. Pre-mount QUIESCE rejected cleanly with CONTROL_RESULT_STATE. */
    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    {
        struct micros_vfs_control_request pre = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 9,
        };
        CHECK(micros_vfs_handle_control(&vstate, &pre, &quiesce_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_STATE);
    }

    /* 2. BUSY unmount fallback triggers whole-volume FSYNC and returns CONTROL_RESULT_IO cleanly. */
    mount_backend.ramfs_call = test_filesystem_call;
    vstate.mfs_root = true;
    calls = 0;
    bad_root_stat = false;
    CHECK(micros_vfs_mount(&vstate, &mount_backend) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);
    vstate.vnodes[1] = (struct micros_vfs_vnode){
        .state = MICROS_VFS_VNODE_ACTIVE, .node = reg_node, .mode = MICROS_RAMFS_MODE_REGULAR | 0644U,
        .local_reference_count = 1, .backend_reference_count = 1, .size = 64,
    };
    vfs_vnode_hash_insert(&vstate, 1);
    vstate.open_files[3] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE, .kind = MICROS_VFS_OBJECT_RAMFS,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    vstate.processes[app_slot].descriptors[3] = 4;

    quiesce_putnodes = 0;
    quiesce_fsyncs = 0;
    quiesce_unmounts = 0;
    quiesce_fail_unmount_busy = true;
    {
        struct micros_vfs_control_request qctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 10,
        };
        CHECK(micros_vfs_handle_control(&vstate, &qctrl, &quiesce_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_IO
              && quiesce_putnodes == 1 && quiesce_unmounts == 1 && quiesce_fsyncs == 1
              && (vstate.shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) == 0
              && micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
    }
    quiesce_fail_unmount_busy = false;

    /* 3. Real end-to-end VFS -> vfs_mfs -> real micros_mfs_handle_request -> mfs_test_disk:
     *    open file + active pipe waiter -> SYNC -> QUIESCE -> real MFS UNMOUNT (nonzero commit_seq)
     *    -> post-unmount non-mutating STAT rejected cleanly -> cold reboot -> clean MFS remount
     *    with MICROS_MFS_MOUNT_FLAG_RECOVERED == 0 and persisted data intact! */
    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    {
        struct micros_vfs_io real_vfs_io = {
            .backend_grant_create = real_grant_create,
            .backend_grant_revoke = real_grant_revoke,
            .client_validate = real_client_validate,
            .client_copy = real_client_copy,
            .tty_call = real_tty_call,
            .reply_application = real_async_reply,
        };
        real_tty_drain_calls = 0;
        struct micros_vfs_mfs real_mount = {
            .endpoint = endpoint,
            .io = &real_vfs_io,
            .exchange = real_mfs_exchange,
        };
        real_vfs_io.context = &real_mount;
        real_vfs_io.ramfs_call = quiesce_mfs_ramfs;

        CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
              == MICROS_VFS_CORE_OK);
        vstate.mfs_root = true;
        CHECK(micros_vfs_mount(&vstate, &real_vfs_io) == MICROS_VFS_CORE_OK);
        CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
              && attached == MICROS_VFS_TRUSTED_OK);
        CHECK(micros_vfs_attach_console(&vstate, app2, 0, &attached) == MICROS_VFS_CORE_OK
              && attached == MICROS_VFS_TRUSTED_OK);

        /* Open and create /hello, write "CLEAN", leave FD open. */
        memcpy(real_client_buf, "/hello", 7);
        {
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 20,
                .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
                .mode = 0644, .grant = 1, .path_length = 7,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK && action.descriptor == 3);
        }
        memcpy(real_client_buf, "CLEAN", 5);
        {
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_WRITE, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 21, .descriptor = 3, .grant = 1, .count = 5,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 5);
        }
        /* Create a pipe on app2 and park app2 as a blocking pipe reader waiter so QUIESCE must cancel it! */
        {
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_PIPE, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app2, .reply_token = 22,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);
            uint32_t rfd = action.descriptor;
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_READ, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app2, .reply_token = 23, .descriptor = rfd, .grant = 1, .count = 4,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && !action.active && vstate.processes[app2_slot].waiter_kind == MICROS_VFS_WAITER_PIPE);
        }
        /* SYNC against real MFS. */
        {
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_SYNC, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 24,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);
        }
        /* Real MFS chroot containment: .. clamping, outside dirfd rejection (RANGE),
         * and rename-out escape rejection (RANGE), then QUIESCE resets chroot for clean MFS unmount! */
        {
            uint32_t root_dfd;
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 239,
                .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY,
                .grant = 1, .path_length = 2,
            };

            memcpy(real_client_buf, "/", 2);
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);
            root_dfd = action.descriptor;

            memcpy(real_client_buf, "/jail", 6);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_MKDIR, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 240, .mode = 0755, .grant = 1, .path_length = 6,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);

            memcpy(real_client_buf, "/jail/sub", 10);
            req.reply_token = 2401;
            req.path_length = 10;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);

            memcpy(real_client_buf, "/jail", 6);
            req.type = MICROS_VFS_MESSAGE_CHROOT;
            req.reply_token = 241;
            req.mode = 0;
            req.path_length = 6;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK
                  && vstate.processes[app_slot].root_vnode != 1);

            /* Before chdir("/"), relative lookup from outside cwd ("hello") must fail with RANGE! */
            memcpy(real_client_buf, "hello", 6);
            req.type = MICROS_VFS_MESSAGE_STAT;
            req.reply_token = 2411;
            req.path_length = 6;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_RANGE);

            /* Move into /sub inside jail; .. clamps to jail (cannot see host /hello). */
            memcpy(real_client_buf, "/sub", 5);
            req.type = MICROS_VFS_MESSAGE_CHDIR;
            req.reply_token = 2412;
            req.path_length = 5;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);

            memcpy(real_client_buf, "../../hello", 12);
            req.type = MICROS_VFS_MESSAGE_STAT;
            req.reply_token = 2413;
            req.path_length = 12;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_NOT_FOUND);

            /* Leaked pre-chroot root_dfd cannot escape jail via statat(root_dfd, "hello") -> RANGE! */
            memcpy(real_client_buf, "hello", 6);
            req.type = MICROS_VFS_MESSAGE_STAT;
            req.reply_token = 2414;
            req.flags = MICROS_VFS_PATH_AT_DIRFD;
            req.dirfd = root_dfd;
            req.path_length = 6;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_RANGE);
            req.flags = 0;
            req.dirfd = 0;

            /* Unjailed app3 renames /jail/sub -> /escaped_sub; jailed app's relative ../hello is blocked (RANGE)! */
            const micros_endpoint_t app3 = (micros_endpoint_t)0x70003U;

            CHECK(micros_vfs_attach_console(&vstate, app3, 0, &attached) == MICROS_VFS_CORE_OK
                  && attached == MICROS_VFS_TRUSTED_OK);
            memcpy(real_client_buf, "/jail/sub\0/escaped_sub", 23);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_RENAME, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app3, .reply_token = 2415, .grant = 1, .path_length = 10, .count = 13,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);

            memcpy(real_client_buf, "../hello", 9);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_STAT, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 2416, .grant = 1, .path_length = 9,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_RANGE);

            /* chdir("/") returns app cleanly to jail root; close root_dfd. */
            memcpy(real_client_buf, "/", 2);
            req.type = MICROS_VFS_MESSAGE_CHDIR;
            req.reply_token = 242;
            req.path_length = 2;
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK
                  && vstate.processes[app_slot].working_directory_vnode == vstate.processes[app_slot].root_vnode);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 243, .descriptor = root_dfd,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_OK);
        }
        /* QUIESCE cancels pipe waiter, closes open MFS file, resets chroot vnode, calls real MFS UNMOUNT. */
        {
            struct micros_vfs_control_request qctrl = {
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_QUIESCE,
                .source = pm_ep,
                .reply_token = 25,
            };
            CHECK(micros_vfs_handle_control(&vstate, &qctrl, &real_vfs_io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK
                  && real_tty_drain_calls == 3
                  && (vstate.shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0
                  && !real_mfs_state.mounted
                  && vstate.processes[app_slot].descriptors[3] == 0
                  && vstate.processes[app_slot].root_vnode == 1
                  && vstate.processes[app_slot].working_directory_vnode == 1
                  && vstate.processes[app2_slot].waiter_kind == MICROS_VFS_WAITER_NONE
                  && micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
            /* Idempotent second QUIESCE succeeds without calling unmounted MFS. */
            qctrl.reply_token = 26;
            CHECK(micros_vfs_handle_control(&vstate, &qctrl, &real_vfs_io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        }
        /* Post-unmount non-mutating STAT rejected cleanly (never touches unmounted MFS or traps). */
        memcpy(real_client_buf, "/hello", 7);
        {
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_STAT, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 27, .grant = 1, .path_length = 7,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.active && action.result == MICROS_VFS_RESULT_READ_ONLY);
        }
        /* Simulate cold power-cycle (drops unflushed live blocks, keeps only flushed stable blocks)
         * and remount MFS: must mount cleanly with MICROS_MFS_MOUNT_FLAG_RECOVERED == 0! */
        mfs_test_reboot(&real_mfs_disk);
        CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
        {
            struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
            struct micros_ipc_message rep;
            struct mfs_test_node root_node;
            struct mfs_test_node file_node;
            char name[] = "hello";
            char readback[8] = {0};

            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
            CHECK((mfs_test_get32(&rep.payload[20]) & MICROS_MFS_MOUNT_FLAG_RECOVERED) == 0);
            root_node = mfs_test_reply_node(&rep);

            req = mfs_test_request(MICROS_MFS_MESSAGE_LOOKUP, root_node);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){name, 5, MICROS_GRANT_PERMISSION_READ};
            mfs_test_put32(&req.payload[16], 1);
            mfs_test_put32(&req.payload[20], 5);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
            file_node = mfs_test_reply_node(&rep);

            req = mfs_test_request(MICROS_MFS_MESSAGE_READ, file_node);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){readback, 5, MICROS_GRANT_PERMISSION_WRITE};
            mfs_test_put64(&req.payload[16], 0);
            mfs_test_put32(&req.payload[24], 5);
            mfs_test_put32(&req.payload[28], 1);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
            CHECK(memcmp(readback, "CLEAN", 5) == 0);
        }
    }
}

static void test_mfs_posix_getdents_generation(void)
{
    static struct micros_vfs_state vstate;
    const micros_endpoint_t pm_ep = 0x20001U;
    const micros_endpoint_t app = 0x50001U;
    enum micros_vfs_trusted_result attached;
    struct micros_vfs_result_action action;
    struct micros_vfs_io real_vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct micros_vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &real_vfs_io,
        .exchange = real_mfs_exchange,
    };
    uint64_t ino_b = 0;
    uint32_t dfd;
    bool found_b = false;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;

        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    real_vfs_io.context = &real_mount;
    real_vfs_io.ramfs_call = quiesce_mfs_ramfs;
    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(micros_vfs_mount(&vstate, &real_vfs_io) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);

    /* Create /a, close it, unlink it -> frees inode slot with generation 1. */
    memcpy(real_client_buf, "/a", 3);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 100,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 3,
        };
        uint32_t fd;

        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        fd = action.descriptor;
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 101, .descriptor = fd,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        memcpy(real_client_buf, "/a", 3);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_UNLINK, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 102, .grant = 1, .path_length = 3,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }

    /* Create /b reusing the freed inode slot (generation == 2), then close /b so vnode is evicted. */
    memcpy(real_client_buf, "/b", 3);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 103,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 3,
        };
        uint32_t fd;

        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        fd = action.descriptor;
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 104, .descriptor = fd,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }

    /* STAT /b -> verify generation >= 2 and record exact st_ino. */
    memcpy(real_client_buf, "/b", 3);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_STAT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 105, .grant = 1, .path_length = 3,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        ino_b = action.position;
        CHECK((ino_b >> 32) == 2U);
    }

    /* Open / and call MICROS_VFS_GETDENTS_POSIX -> "b" must report exact d_ino == st_ino (gen 2)! */
    memcpy(real_client_buf, "/", 2);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 106, .open_flags = MICROS_VFS_OPEN_READ,
            .grant = 1, .path_length = 2,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        dfd = action.descriptor;
    }
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_GETDENTS, .version = MICROS_VFS_PROTOCOL_VERSION,
            .flags = MICROS_VFS_GETDENTS_POSIX,
            .source = app, .reply_token = 107, .descriptor = dfd, .grant = 1, .count = 256,
        };
        size_t off = 0;

        CHECK(micros_vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK
              && action.mode == MICROS_VFS_GETDENTS_POSIX && action.transferred_count > 0);
        while (off < action.transferred_count) {
            uint64_t d_ino = 0;
            uint16_t d_reclen = 0;

            memcpy(&d_ino, real_client_buf + off, 8);
            memcpy(&d_reclen, real_client_buf + off + 8, 2);
            CHECK(d_reclen >= 16U && (d_reclen % 8U) == 0 && off + d_reclen <= action.transferred_count);
            if (strcmp((const char *)(real_client_buf + off + 11), "b") == 0) {
                CHECK(d_ino == ino_b && real_client_buf[off + 10] == 8U);
                found_b = true;
            }
            off += d_reclen;
        }
        CHECK(found_b);
    }
}

static unsigned sio_fsync_calls;

static enum micros_vfs_backend_status sio_counting_ramfs(
    void *ctx,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    if (request->operation == MICROS_VFS_RAMFS_FSYNC) {
        ++sio_fsync_calls;
    }
    return quiesce_mfs_ramfs(ctx, request, response);
}

static void test_mfs_synchronized_io(void)
{
    static struct micros_vfs_state vstate;
    const micros_endpoint_t pm_ep = 0x20001U;
    const micros_endpoint_t app = 0x50001U;
    enum micros_vfs_trusted_result attached;
    struct micros_vfs_result_action action;
    struct micros_vfs_io sio_io = {
        .context = NULL,
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .ramfs_call = sio_counting_ramfs,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct micros_vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &sio_io,
        .exchange = real_mfs_exchange,
    };
    uint32_t fd_sync = 0;
    uint32_t fd_plain = 0;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req =
            mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;

        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    sio_io.context = &real_mount;
    sio_fsync_calls = 0;
    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(micros_vfs_mount(&vstate, &sio_io) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);

    /* Open /sio with DSYNC | RSYNC. */
    memcpy(real_client_buf, "/sio", 5);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 200,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE
                | MICROS_VFS_OPEN_DSYNC | MICROS_VFS_OPEN_RSYNC,
            .mode = 0644, .grant = 1, .path_length = 5,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        fd_sync = action.descriptor;
    }
    /* F_GETFL reports DSYNC | RSYNC, and F_SETFL(NONBLOCK) preserves them. */
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_FCNTL, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 201, .descriptor = fd_sync,
            .command = MICROS_VFS_FCNTL_GETFL,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK
              && action.descriptor == (MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                  | MICROS_VFS_OPEN_DSYNC | MICROS_VFS_OPEN_RSYNC));
        req.reply_token = 202;
        req.command = MICROS_VFS_FCNTL_SETFL;
        req.argument = MICROS_VFS_OPEN_NONBLOCK | MICROS_VFS_OPEN_DSYNC;
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        req.reply_token = 203;
        req.command = MICROS_VFS_FCNTL_GETFL;
        req.argument = 0;
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK
              && action.descriptor == (MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                  | MICROS_VFS_OPEN_NONBLOCK | MICROS_VFS_OPEN_DSYNC | MICROS_VFS_OPEN_RSYNC));
    }
    /* Write to DSYNC file automatically issues 1 MFS FSYNC. */
    memcpy(real_client_buf, "syncdata", 8);
    sio_fsync_calls = 0;
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_WRITE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 204, .descriptor = fd_sync, .grant = 1, .count = 8,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 8);
        CHECK(sio_fsync_calls == 1U);
    }
    /* Seek back to 0 and read from RSYNC | DSYNC file -> automatically issues 1 MFS FSYNC. */
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_LSEEK, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 205, .descriptor = fd_sync,
            .command = MICROS_VFS_SEEK_SET, .seek_offset = 0,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
    }
    memset(real_client_buf, 0, 16);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_READ, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 206, .descriptor = fd_sync, .grant = 1, .count = 8,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 8
              && memcmp(real_client_buf, "syncdata", 8) == 0);
        CHECK(sio_fsync_calls == 2U);
    }
    /* pwrite()/pread() via MAP_IO_USER_FD on DSYNC | RSYNC also automatically issue MFS FSYNC! */
    memcpy(real_client_buf, "PWRITE!!", 8);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2061, .descriptor = fd_sync,
            .command = MICROS_VFS_MAP_IO_PWRITE, .argument = MICROS_VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 8,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 8);
        CHECK(sio_fsync_calls == 3U);
    }
    memset(real_client_buf, 0, 16);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2062, .descriptor = fd_sync,
            .command = MICROS_VFS_MAP_IO_PREAD, .argument = MICROS_VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 8,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 8
              && memcmp(real_client_buf, "PWRITE!!", 8) == 0);
        CHECK(sio_fsync_calls == 4U);
    }
    /* Plain open/write/pwrite/pread without SYNC/DSYNC/RSYNC performs 0 automatic FSYNCs. */
    memcpy(real_client_buf, "/plain", 7);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 207,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 7,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        fd_plain = action.descriptor;
    }
    memcpy(real_client_buf, "abcd", 4);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_WRITE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 208, .descriptor = fd_plain, .grant = 1, .count = 4,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 4);
        CHECK(sio_fsync_calls == 4U);
    }
    memcpy(real_client_buf, "efgh", 4);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 209, .descriptor = fd_plain,
            .command = MICROS_VFS_MAP_IO_PWRITE, .argument = MICROS_VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 4,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &sio_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 4);
        CHECK(sio_fsync_calls == 4U);
    }
    CHECK(micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
}

static void test_mfs_chroot_inode2_regression(void)
{
    static struct micros_vfs_state vstate;
    struct micros_vfs_result_action action;
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t pm_ep = (micros_endpoint_t)0x20001U;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    const micros_endpoint_t app2 = (micros_endpoint_t)0x60002U;
    const size_t app_slot = app & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    uint32_t root_dfd;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    struct micros_vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
    };
    struct micros_vfs_mfs mount = {
        .endpoint = endpoint,
        .io = &vfs_io,
        .exchange = real_mfs_exchange,
    };
    vfs_io.context = &mount;
    vfs_io.ramfs_call = quiesce_mfs_ramfs;

    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(micros_vfs_mount(&vstate, &vfs_io) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_attach_console(&vstate, app2, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);

    /* First allocated object is /d2 -> MFS inode 2 -> encoded low 32 bits == 1 == MICROS_MFS_ROOT_INODE! */
    struct micros_vfs_request req = {
        .type = MICROS_VFS_MESSAGE_MKDIR, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 300, .mode = 0755, .grant = 1, .path_length = 4,
    };
    memcpy(real_client_buf, "/d2", 4);
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    memcpy(real_client_buf, "/d2/sub", 8);
    req.reply_token = 301;
    req.path_length = 8;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    memcpy(real_client_buf, "/d2/sub/f", 10);
    req.type = MICROS_VFS_MESSAGE_OPEN;
    req.reply_token = 302;
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    req.path_length = 10;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 303, .descriptor = action.descriptor,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    memcpy(real_client_buf, "/outside", 9);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 304,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
        .mode = 0644, .grant = 1, .path_length = 9,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 305, .descriptor = action.descriptor,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    /* Unjailed relative lookup from /d2/sub (depth 2 under inode 2) MUST succeed! */
    memcpy(real_client_buf, "/d2/sub", 8);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CHDIR, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 306, .grant = 1, .path_length = 8,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    memcpy(real_client_buf, "f", 2);
    req.type = MICROS_VFS_MESSAGE_STAT;
    req.reply_token = 307;
    req.path_length = 2;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    memcpy(real_client_buf, "../../outside", 14);
    req.reply_token = 308;
    req.path_length = 14;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);

    /* Open pre-chroot root_dfd, then chroot app into /d2 (inode 2, encoded == 1)! */
    memcpy(real_client_buf, "/", 2);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 309,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY,
        .grant = 1, .path_length = 2,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    root_dfd = action.descriptor;

    memcpy(real_client_buf, "/d2", 4);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CHROOT, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 310, .grant = 1, .path_length = 4,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    /* Confirm jail root really is MFS inode 2 (encoded low 32 bits == 1). */
    CHECK((uint32_t)vstate.vnodes[vstate.processes[app_slot].root_vnode - 1].node == 1U);

    /* Leaked root_dfd outside /d2 (inode 2) MUST still be blocked with RANGE! */
    memcpy(real_client_buf, "outside", 8);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_STAT, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 311, .flags = MICROS_VFS_PATH_AT_DIRFD,
        .dirfd = root_dfd, .grant = 1, .path_length = 8,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_RANGE);

    /* Outside cwd (app2 at / after chroot("/d2")) MUST also be blocked with RANGE! */
    memcpy(real_client_buf, "/d2", 4);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CHROOT, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app2, .reply_token = 312, .grant = 1, .path_length = 4,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    memcpy(real_client_buf, "outside", 8);
    req.type = MICROS_VFS_MESSAGE_STAT;
    req.reply_token = 313;
    req.path_length = 8;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_RANGE);

    /* Inside /d2 (app cwd == /d2/sub), relative lookup "f" succeeds and "../../outside" clamps to /d2 (NOT_FOUND). */
    memcpy(real_client_buf, "f", 2);
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_STAT, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 314, .grant = 1, .path_length = 2,
    };
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_OK);
    memcpy(real_client_buf, "../../outside", 14);
    req.reply_token = 315;
    req.path_length = 14;
    CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
          && action.result == MICROS_VFS_RESULT_NOT_FOUND);

    CHECK(micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
}

static void fill_mount_wire_in_client_buf(
    const char *src, const char *tgt, const char *fs, uint32_t flags, const char *opts
)
{
    struct micros_vfs_mount_wire w;

    memset(&w, 0, sizeof(w));
    w.flags = flags;
    w.source_len = (uint32_t)strlen(src);
    w.target_len = (uint32_t)strlen(tgt);
    w.fstype_len = (uint32_t)strlen(fs);
    w.options_len = (uint32_t)strlen(opts);
    memcpy(w.source, src, w.source_len);
    memcpy(w.target, tgt, w.target_len);
    memcpy(w.fstype, fs, w.fstype_len);
    memcpy(w.options, opts, w.options_len);
    memcpy(real_client_buf, &w, sizeof(w));
}

static void test_mfs_dynamic_mounts_nested_quiesce(void)
{
    static struct micros_vfs_state vstate;
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action cact;
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t pm_ep = (micros_endpoint_t)0x20001U;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    struct micros_vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct micros_vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &vfs_io,
        .exchange = real_mfs_exchange,
    };
    vfs_io.context = &real_mount;
    vfs_io.ramfs_call = quiesce_mfs_ramfs;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(micros_vfs_mount(&vstate, &vfs_io) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);

    /* Create /a, /b, /src on real MFS */
    static const char *const mdirs[] = {"/a", "/b", "/src"};
    for (size_t i = 0U; i < sizeof(mdirs) / sizeof(mdirs[0]); ++i) {
        size_t len = strlen(mdirs[i]) + 1U;
        memcpy(real_client_buf, mdirs[i], len);
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MKDIR, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 400 + i, .mode = 0755, .grant = 1, .path_length = (uint32_t)len,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }

    /* Mount tmpfs at /a (slot 1) and /b (slot 2), then umount /a (freeing slot 1),
     * create /b/sub inside tmpfs slot 2, and bind /src onto /b/sub (reusing slot 1 as CHILD of slot 2!). */
    fill_mount_wire_in_client_buf("tmpfs", "/a", "tmpfs", 0U, "size=8k");
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 410, .grant = 1,
            .path_length = (uint32_t)sizeof(struct micros_vfs_mount_wire),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }
    fill_mount_wire_in_client_buf("tmpfs", "/b", "tmpfs", 0U, "size=8k");
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 411, .grant = 1,
            .path_length = (uint32_t)sizeof(struct micros_vfs_mount_wire),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }
    memcpy(real_client_buf, "/a", 3);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_UMOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 412, .grant = 1, .path_length = 3,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }
    memcpy(real_client_buf, "/b/sub", 7);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MKDIR, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 413, .mode = 0755, .grant = 1, .path_length = 7,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }
    fill_mount_wire_in_client_buf("/src", "/b/sub", "", MICROS_VFS_MOUNT_BIND | MICROS_VFS_MOUNT_RDONLY, "");
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 414, .grant = 1,
            .path_length = (uint32_t)sizeof(struct micros_vfs_mount_wire),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
        CHECK(vstate.mounts[1].parent_mount_id == 2U && vstate.dynamic_mount_count == 2U);
    }
    /* Verify getdents on MFS-hosted tmpfs /b returns exact 64-bit d_ino matching stat("/b/sub") (before crossing)
     * and open file inside /b stays open across QUIESCE. */
    memcpy(real_client_buf, "/b/openf", 9);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 415,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 9,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK);
    }
    /* QUIESCE must tear down slot 1 (child bind) BEFORE slot 2 (parent tmpfs) and cleanly UNMOUNT real MFS! */
    {
        struct micros_vfs_control_request qctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 416,
        };
        CHECK(micros_vfs_handle_control(&vstate, &qctrl, &vfs_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK
              && vstate.dynamic_mount_count == 0U
              && (vstate.shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0
              && !real_mfs_state.mounted
              && micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
    }
    /* Cold power-cycle remount must be CLEAN (MICROS_MFS_MOUNT_FLAG_RECOVERED == 0)! */
    mfs_test_reboot(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
        struct micros_ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
        CHECK((mfs_test_get32(&rep.payload[20]) & MICROS_MFS_MOUNT_FLAG_RECOVERED) == 0);
    }
}

static bool mock_vm_swap_active;
static uint32_t mock_vm_swap_pages;
static uint32_t mock_vm_reclaim_limit;
static uint32_t mock_vm_swap_staged_total;
static uint32_t mock_vm_swap_staged_loaded;

static enum micros_vfs_result mock_vfs_vm_swap_ctl(
    void *ctx, uint32_t op, const struct micros_vm_swap_chunk_desc *chunk,
    uint32_t arg, uint32_t *val_out
)
{
    (void)ctx;
    if (op == MICROS_VM_SWAP_CTL_LOAD_CHUNK) {
        if (mock_vm_swap_active || chunk == NULL || chunk->disk_blocks == NULL
            || chunk->slot_count == 0U || chunk->total_slots == 0U) {
            return MICROS_VFS_RESULT_BUSY;
        }
        if (chunk->start_slot == 0U) {
            mock_vm_swap_staged_total = chunk->total_slots;
            mock_vm_swap_staged_loaded = 0U;
        } else if (chunk->total_slots != mock_vm_swap_staged_total
            || chunk->start_slot != mock_vm_swap_staged_loaded) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        mock_vm_swap_staged_loaded += chunk->slot_count;
        if (val_out != NULL) *val_out = mock_vm_swap_staged_loaded;
        return MICROS_VFS_RESULT_OK;
    }
    if (op == MICROS_VM_SWAP_CTL_ACTIVATE) {
        if (mock_vm_swap_active || arg == 0U
            || mock_vm_swap_staged_total != arg
            || mock_vm_swap_staged_loaded != arg) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        mock_vm_swap_active = true;
        mock_vm_swap_pages = arg;
        mock_vm_swap_staged_total = 0U;
        mock_vm_swap_staged_loaded = 0U;
        if (val_out != NULL) *val_out = mock_vm_swap_pages;
        return MICROS_VFS_RESULT_OK;
    }
    if (op == MICROS_VM_SWAP_CTL_ABORT) {
        mock_vm_swap_staged_total = 0U;
        mock_vm_swap_staged_loaded = 0U;
        if (val_out != NULL) *val_out = 0U;
        return MICROS_VFS_RESULT_OK;
    }
    if (op == MICROS_VM_SWAP_CTL_OFF) {
        if (!mock_vm_swap_active) return MICROS_VFS_RESULT_MALFORMED;
        mock_vm_swap_active = false;
        mock_vm_swap_pages = 0U;
        if (val_out != NULL) *val_out = 0U;
        return MICROS_VFS_RESULT_OK;
    }
    if (op == MICROS_VM_SWAP_CTL_GET_LIMIT) {
        if (val_out != NULL) *val_out = mock_vm_reclaim_limit;
        return MICROS_VFS_RESULT_OK;
    }
    if (op == MICROS_VM_SWAP_CTL_SET_LIMIT) {
        if (arg != 0U && (arg < 4U || arg > 32768U)) return MICROS_VFS_RESULT_MALFORMED;
        mock_vm_reclaim_limit = arg;
        if (val_out != NULL) *val_out = mock_vm_reclaim_limit;
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_MALFORMED;
}

static bool mock_vfs_query_vm_stats(void *ctx, struct micros_vm_stats_snapshot *out)
{
    (void)ctx;
    memset(out, 0, sizeof(*out));
    out->version = MICROS_VM_STATS_VERSION;
    out->size = MICROS_VM_STATS_SNAPSHOT_SIZE;
    out->total_frames = 32768U;
    out->free_frames = 30000U;
    out->swap_total_pages = mock_vm_swap_pages;
    out->swap_used_pages = mock_vm_swap_active ? 2U : 0U;
    out->swap_in_pages = 5U;
    out->swap_out_pages = 7U;
    out->clock_scans = 11U;
    out->clock_minor_faults = 3U;
    out->mlocked_pages = 4U;
    out->oom_kills = 1U;
    return true;
}

static void test_vfs_mfs_swap_and_proc(void)
{
    static struct micros_vfs_state vstate;
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action cact;
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t pm_ep = (micros_endpoint_t)0x20001U;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    const size_t app_slot = app & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    struct micros_vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
        .query_vm_stats = mock_vfs_query_vm_stats,
        .vm_swap_ctl = mock_vfs_vm_swap_ctl,
    };
    struct micros_vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &vfs_io,
        .exchange = real_mfs_exchange,
    };
    vfs_io.context = &real_mount;
    vfs_io.ramfs_call = quiesce_mfs_ramfs;
    mock_vm_swap_active = false;
    mock_vm_swap_pages = 0U;
    mock_vm_reclaim_limit = 0U;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(micros_mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct micros_ipc_message req = mfs_test_request(MICROS_MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct micros_ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }
    CHECK(micros_vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(micros_vfs_mount(&vstate, &vfs_io) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&vstate, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);

    /* Create /swapfile directly via MFS with valid MICROSSWP1 header + 4 allocated data blocks. */
    {
        uint8_t page[MICROS_MFS_BLOCK_SIZE];
        struct micros_ipc_message req, rep;
        struct mfs_test_node rnode = {MICROS_MFS_ROOT_INODE, 1};
        struct mfs_test_node snode;
        char sname[] = "swapfile";

        req = mfs_test_request(MICROS_MFS_MESSAGE_CREATE, rnode);
        real_mfs_disk.grants[1] = (struct mfs_test_grant){sname, 8U, MICROS_GRANT_PERMISSION_READ};
        mfs_test_put32(&req.payload[16], 1U);
        mfs_test_put32(&req.payload[20], 8U);
        mfs_test_put32(&req.payload[24], 0600U);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
        snode = mfs_test_reply_node(&rep);

        memset(page, 0, sizeof(page));
        for (uint32_t b = 1U; b <= 4U; ++b) {
            req = mfs_test_request(MICROS_MFS_MESSAGE_WRITE, snode);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){page, sizeof(page), MICROS_GRANT_PERMISSION_READ};
            mfs_test_put64(&req.payload[16], (uint64_t)b * MICROS_MFS_BLOCK_SIZE);
            mfs_test_put32(&req.payload[24], sizeof(page));
            mfs_test_put32(&req.payload[28], 1U);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
        }
        mfs_test_put32(page + 0U, 1U);
        mfs_test_put32(page + 4U, 4096U);
        mfs_test_put32(page + 8U, 4U);
        mfs_test_put32(page + 12U, 0U);
        memcpy(page + 4086U, "MICROSSWP1", 10U);
        uint64_t h = UINT64_C(0xcbf29ce484222325);
        for (size_t i = 0; i < 16U; ++i) { h ^= page[i]; h *= UINT64_C(0x100000001b3); }
        for (size_t i = 4086U; i < 4096U; ++i) { h ^= page[i]; h *= UINT64_C(0x100000001b3); }
        mfs_test_put64(page + 16U, h);
        req = mfs_test_request(MICROS_MFS_MESSAGE_WRITE, snode);
        real_mfs_disk.grants[1] = (struct mfs_test_grant){page, sizeof(page), MICROS_GRANT_PERMISSION_READ};
        mfs_test_put64(&req.payload[16], 0U);
        mfs_test_put32(&req.payload[24], sizeof(page));
        mfs_test_put32(&req.payload[28], 1U);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);

        req = mfs_test_request(MICROS_MFS_MESSAGE_PUTNODE, snode);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MICROS_MFS_RESULT_OK);
    }

    /* Non-root swapon rejected with PERM. */
    vstate.processes[app_slot].euid = 1000U;
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 500, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_PERM);
    }
    vstate.processes[app_slot].euid = 0U;

    /* Root swapon succeeds, pins MFS inode, activates mock VM swap! */
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 501, .grant = 1, .path_length = 10,
            .argument = 0x8000U | 7U,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        CHECK(vstate.swap_active && mock_vm_swap_active && mock_vm_swap_pages == 4U
              && vstate.swap_priority == 7 && real_mfs_state.swap_pinned_ino != 0U);
    }

    /* Unlinking active swapfile returns BUSY; remounting '/' read-only while swap active also returns BUSY! */
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_UNLINK, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 502, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_BUSY);

        struct micros_vfs_mount_wire mw = {0};
        mw.flags = MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY;
        mw.target_len = 1U;
        mw.target[0] = '/';
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 503, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_BUSY);
    }

    /* Read /proc/swaps, /proc/meminfo, /proc/vmstat, and write/read /proc/sys/vm/reclaim_limit! */
    {
        const char *paths[] = {"/proc/swaps", "/proc/meminfo", "/proc/vmstat"};
        const char *expect[] = {"/swapfile\tfile\t\t16\t\t8\t\t7\n", "SwapTotal:\t16 kB\n", "oom_kill 1\n"};

        for (size_t i = 0; i < 3U; ++i) {
            uint32_t fd = 0;
            size_t plen = strlen(paths[i]) + 1U;

            memcpy(real_client_buf, paths[i], plen);
            struct micros_vfs_request req = {
                .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 510 + i * 3,
                .open_flags = MICROS_VFS_OPEN_READ, .grant = 1, .path_length = (uint32_t)plen,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_OK);
            fd = action.descriptor;
            memset(real_client_buf, 0, sizeof(real_client_buf));
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_READ, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 511 + i * 3, .descriptor = fd,
                .grant = 1, .count = sizeof(real_client_buf) - 1U,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_OK && action.transferred_count > 0);
            real_client_buf[action.transferred_count] = '\0';
            CHECK(strstr((const char *)real_client_buf, expect[i]) != NULL);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 512 + i * 3, .descriptor = fd,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_OK);
        }

        /* Write "24\n" to /proc/sys/vm/reclaim_limit and read back "24\n". */
        const char *rp = "/proc/sys/vm/reclaim_limit";
        size_t rlen = strlen(rp) + 1U;
        uint32_t fd = 0;

        memcpy(real_client_buf, rp, rlen);
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 530,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
            .grant = 1, .path_length = (uint32_t)rlen,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        fd = action.descriptor;
        memcpy(real_client_buf, "24\n", 3U);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_WRITE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 531, .descriptor = fd, .grant = 1, .count = 3U,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && mock_vm_reclaim_limit == 24U);
        memset(real_client_buf, 0, sizeof(real_client_buf));
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_READ, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 532, .descriptor = fd, .grant = 1, .count = 16U,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK
              && action.transferred_count == 3U && memcmp(real_client_buf, "24\n", 3U) == 0);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 533, .descriptor = fd,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
    }

    /* swapoff unpins cleanly, verify RO root rejects swapon & writable MAP_SHARED pin rejects swapon,
     * then re-swapon and QUIESCE cleanly unmounts MFS even with swap active! */
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct micros_vfs_request req = {
            .type = MICROS_VFS_MESSAGE_SWAPOFF, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 540, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK
              && !vstate.swap_active && !mock_vm_swap_active && real_mfs_state.swap_pinned_ino == 0U);

        /* Remount '/' RO -> swapon must return READ_ONLY, then remount RW. */
        struct micros_vfs_mount_wire mw = {0};
        mw.flags = MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY;
        mw.target_len = 1U;
        mw.target[0] = '/';
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 541, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 542, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_READ_ONLY);

        mw.flags = MICROS_VFS_MOUNT_REMOUNT;
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_MOUNT, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 543, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);

        /* Loopback-pinned /swapfile must reject swapon with BUSY! */
        {
            struct micros_blkctl_wire bw = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = 0U};

            memcpy(bw.path, "/swapfile", 10);
            bw.path_len = 9U;
            memcpy(real_client_buf, &bw, sizeof(bw));
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_BLKCTL, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5431, .grant = 1, .path_length = sizeof(bw),
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_OK);

            memcpy(real_client_buf, "/swapfile", 10);
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5432, .grant = 1, .path_length = 10,
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_BUSY);

            memset(&bw, 0, sizeof(bw));
            bw.op = MICROS_BLKCTL_LOOP_DETACH;
            bw.index = 0U;
            memcpy(real_client_buf, &bw, sizeof(bw));
            req = (struct micros_vfs_request){
                .type = MICROS_VFS_MESSAGE_BLKCTL, .version = MICROS_VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5433, .grant = 1, .path_length = sizeof(bw),
            };
            CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
                  && action.result == MICROS_VFS_RESULT_OK);
        }

        /* Writable MAP_SHARED pin on /swapfile (even after FD closed!) must reject swapon with BUSY. */
        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 544, .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
            .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        uint32_t sfd = action.descriptor;
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 545, .descriptor = sfd,
            .command = MICROS_VFS_MAP_IO_AUTH_PIN,
            .argument = MICROS_VFS_MAP_IO_AUTH_WRITE,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);
        uint32_t pin_id = action.descriptor;
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_CLOSE, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 546, .descriptor = sfd,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 547, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_BUSY);

        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 548, .descriptor = pin_id,
            .command = MICROS_VFS_MAP_IO_UNPIN,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_SWAPON, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 549, .grant = 1, .path_length = 10,
        };
        CHECK(micros_vfs_handle_request(&vstate, &req, &vfs_io, &action) == MICROS_VFS_CORE_OK
              && action.result == MICROS_VFS_RESULT_OK && vstate.swap_active);
    }
    {
        struct micros_vfs_control_request qctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 550,
        };
        CHECK(micros_vfs_handle_control(&vstate, &qctrl, &vfs_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK
              && !vstate.swap_active && !mock_vm_swap_active
              && !real_mfs_state.mounted && real_mfs_state.swap_pinned_ino == 0U);
    }
    CHECK(micros_vfs_state_validate(&vstate) == MICROS_VFS_CORE_OK);
}

static enum micros_mfs_result failed_putnode_result = MICROS_MFS_RESULT_IO;

static micros_runtime_result_t exchange_failed_volume(
    micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    CHECK(peer == endpoint && load32(message->payload) == MICROS_MFS_PROTOCOL_VERSION);
    if (message->type == MICROS_MFS_MESSAGE_LOOKUP && calls == 0) {
        /* First component ("persist") resolves from cache before the disk fails. */
        ++calls;
        result_message(message, MICROS_MFS_RESULT_OK);
        store32(message->payload + 12, 2);
        store32(message->payload + 16, 9);
        store32(message->payload + 20, MICROS_MFS_MODE_DIRECTORY | 0755U);
        store32(message->payload + 24, 4096);
        return MICROS_SYSCALL_ABI_OK;
    }
    ++calls;
    if (message->type == MICROS_MFS_MESSAGE_PUTNODE) {
        result_message(message, failed_putnode_result);
        return MICROS_SYSCALL_ABI_OK;
    }
    result_message(message, MICROS_MFS_RESULT_IO);
    return MICROS_SYSCALL_ABI_OK;
}

static void test_mfs_failed_volume_putnode_io_no_invariant(void)
{
    struct micros_vfs_io io = {
        .backend_grant_create = grant_create,
        .backend_grant_revoke = grant_revoke,
    };
    struct micros_vfs_mfs mount = {
        .io = &io,
        .exchange = exchange_failed_volume,
        .endpoint = endpoint,
    };
    static const uint8_t path[] = "/persist/cgdemo.c";
    struct micros_vfs_ramfs_request req = {
        .operation = MICROS_VFS_RAMFS_LOOKUP,
        .root = root,
        .start = root,
        .path = path,
        .length = sizeof(path),
    };
    struct micros_vfs_ramfs_response resp = {0};

    /* Component 1 ("persist") succeeds, component 2 ("cgdemo.c") hits MFS IO failure,
     * and PUTNODE cleanup on the held "persist" inode also receives MICROS_MFS_RESULT_IO
     * because MFS latched state->failed. VFS must return EIO cleanly, not INVARIANT. */
    calls = 0;
    grants = 0;
    expected_permission = MICROS_GRANT_PERMISSION_READ;
    failed_putnode_result = MICROS_MFS_RESULT_IO;
    CHECK(micros_vfs_mfs_call(&mount, &req, &resp) == MICROS_VFS_BACKEND_OK
          && resp.result == MICROS_RAMFS_RESULT_STATE
          && resp.failure == MICROS_VFS_RESULT_IO
          && calls == 3 && grants == 0);

    /* Direct PUTNODE on a failed MFS volume (e.g. closing an open FD or releasing parent dir)
     * must also unwind cleanly rather than trapping VFS. */
    req = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_PUTNODE,
        .node = UINT64_C(0x0000000900000001),
        .count = 1,
    };
    CHECK(micros_vfs_mfs_call(&mount, &req, &resp) == MICROS_VFS_BACKEND_OK);

    /* Non-IO protocol error (MICROS_MFS_RESULT_STATE) on PUTNODE still fails closed. */
    failed_putnode_result = MICROS_MFS_RESULT_STATE;
    CHECK(micros_vfs_mfs_call(&mount, &req, &resp) == MICROS_VFS_BACKEND_INVARIANT);
}

int main(void)
{
    test_lookup();
    test_mount();
    test_symlink_policy();
    test_mfs_mutations_and_fifo();
    test_fsync_errors_and_map_file_truncate();
    test_mfs_sync_and_quiesce_unmount();
    test_mfs_posix_getdents_generation();
    test_mfs_synchronized_io();
    test_mfs_chroot_inode2_regression();
    test_mfs_dynamic_mounts_nested_quiesce();
    test_vfs_mfs_swap_and_proc();
    test_mfs_failed_volume_putnode_io_no_invariant();
    return EXIT_SUCCESS;
}
