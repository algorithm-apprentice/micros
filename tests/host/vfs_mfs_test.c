#include "servers/vfs/vfs_mfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/vm/vm_file_protocol.h"
#include "micros/mfs.h"
#include "micros/runtime.h"
#include "servers/vfs/vfs_file.h"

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
    (void)data;
    (void)length;
    CHECK(grantee == endpoint && direction == MICROS_GRANT_PERMISSION_READ);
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
    CHECK(calls == 16 && grants == 0);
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
        CHECK(calls == 16 && grants == 0);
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
    state.open_files[3] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE, .kind = MICROS_VFS_OBJECT_RAMFS,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    state.processes[0].descriptors[3] = 4;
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
        result_message(message, MICROS_MFS_RESULT_OK);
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

static void test_mfs_sync_and_quiesce_unmount(void)
{
    static struct micros_vfs_state state;
    struct micros_vfs_io mount_backend = io;
    struct micros_vfs_mfs mount = {.endpoint = endpoint, .io = &io, .exchange = exchange_quiesce};
    struct micros_vfs_io quiesce_io = {.context = &mount, .ramfs_call = quiesce_mfs_ramfs};
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action cact;
    enum micros_vfs_trusted_result attached;
    const micros_endpoint_t pm_ep = (micros_endpoint_t)0x20001U;
    const micros_endpoint_t app = (micros_endpoint_t)0x50001U;
    const uint64_t reg_node = (UINT64_C(2) << 32) | 4U;

    mount_backend.ramfs_call = test_filesystem_call;
    CHECK(micros_vfs_state_initialize(&state, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == MICROS_VFS_CORE_OK);
    state.mfs_root = true;
    calls = 0;
    bad_root_stat = false;
    CHECK(micros_vfs_mount(&state, &mount_backend) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_attach_console(&state, app, 0, &attached) == MICROS_VFS_CORE_OK
          && attached == MICROS_VFS_TRUSTED_OK);
    /* Give app an open regular file FD on MFS so QUIESCE must release it before UNMOUNT! */
    state.vnodes[1] = (struct micros_vfs_vnode){
        .state = MICROS_VFS_VNODE_ACTIVE, .node = reg_node, .mode = MICROS_RAMFS_MODE_REGULAR | 0644U,
        .local_reference_count = 1, .backend_reference_count = 1, .size = 64,
    };
    state.open_files[3] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE, .kind = MICROS_VFS_OBJECT_RAMFS,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    state.processes[0].descriptors[3] = 4;

    quiesce_putnodes = 0;
    quiesce_fsyncs = 0;
    quiesce_unmounts = 0;
    {
        const struct micros_vfs_request sync_req = {
            .type = MICROS_VFS_MESSAGE_SYNC, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 10,
        };
        CHECK(micros_vfs_handle_request(&state, &sync_req, &quiesce_io, &action) == MICROS_VFS_CORE_OK
              && action.active && action.result == MICROS_VFS_RESULT_OK && quiesce_fsyncs == 1);
    }
    {
        struct micros_vfs_control_request qctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 11,
        };
        CHECK(micros_vfs_handle_control(&state, &qctrl, &quiesce_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK
              && quiesce_putnodes == 1 && quiesce_unmounts == 1
              && state.processes[0].descriptors[3] == 0
              && (state.shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0
              && micros_vfs_state_validate(&state) == MICROS_VFS_CORE_OK);
        /* Idempotent second QUIESCE does not re-call MFS UNMOUNT */
        qctrl.reply_token = 12;
        CHECK(micros_vfs_handle_control(&state, &qctrl, &quiesce_io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK && quiesce_unmounts == 1);
    }
}

int main(void)
{
    test_lookup();
    test_mount();
    test_symlink_policy();
    test_mfs_mutations_and_fifo();
    test_fsync_errors_and_map_file_truncate();
    test_mfs_sync_and_quiesce_unmount();
    return EXIT_SUCCESS;
}
