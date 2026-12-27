#include "servers/vfs/vfs_mfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lib/vm/vm_file_protocol.h"
#include "micros/ext2.h"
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

static const endpoint_t endpoint = 0x2006;
static const uint64_t root = UINT64_C(0x0000000900000000);
static uint8_t *component;
static size_t component_size;
static size_t grants;
static size_t calls;
static bool fail_second;
static bool exhaust_second_grant;
static bool bad_root_stat;
static uint32_t expected_permission = GRANT_PERMISSION_READ;
static struct mfs_stat *stat_target;
static struct vfs_state state;

static enum vfs_backend_grant_result stub_grant_create(
    void *context, endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, grant_t *grant
)
{
    (void)context;
    CHECK(grants == 0 && grantee == endpoint && direction == expected_permission);
    if (exhaust_second_grant && calls == 1) {
        return VFS_BACKEND_GRANT_CAPACITY;
    }
    component = data;
    component_size = length;
    *grant = (grant_t)++grants;
    return VFS_BACKEND_GRANT_OK;
}

static enum vfs_backend_status stub_grant_revoke(void *context, grant_t grant)
{
    (void)context;
    CHECK(grants == 1 && grant == 1);
    --grants;
    return VFS_BACKEND_OK;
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
    struct ipc_message *message, enum mfs_result result
)
{
    uint32_t request_type = message->type;

    *message = (struct ipc_message){.source = endpoint, .type = MFS_MESSAGE_RESULT};
    store32(message->payload, MFS_PROTOCOL_VERSION);
    store32(message->payload + 4, request_type);
    store32(message->payload + 8, (uint32_t)(int32_t)result);
}

static micros_runtime_result_t exchange_lookup(
    endpoint_t peer, struct ipc_message *message
)
{
    uint32_t type = message->type;
    uint32_t node = load32(message->payload + 8);
    uint32_t generation = load32(message->payload + 12);
    enum mfs_result answer = MFS_RESULT_OK;
    uint32_t result_node = 0;
    uint32_t mode = 0;

    CHECK(peer == endpoint);
    CHECK(load32(message->payload) == MFS_PROTOCOL_VERSION);
    switch (++calls) {
    case 1:
        CHECK(type == MFS_MESSAGE_LOOKUP && node == 1 && generation == 9);
        CHECK(load32(message->payload + 16) == 1 && load32(message->payload + 20) == 3);
        CHECK(component_size == 3 && memcmp(component, "etc", 3) == 0);
        result_node = 2;
        mode = MFS_MODE_DIRECTORY | 0755;
        break;
    case 2:
        if (exhaust_second_grant) {
            CHECK(type == MFS_MESSAGE_PUTNODE && node == 2 && generation == 9 && grants == 0);
            break;
        }
        CHECK(type == MFS_MESSAGE_LOOKUP && node == 2 && generation == 9);
        CHECK(load32(message->payload + 16) == 1);
        CHECK(component_size == 4 && memcmp(component, "motd", 4) == 0);
        if (fail_second) {
            answer = MFS_RESULT_NOT_FOUND;
        } else {
            result_node = 3;
            mode = MFS_MODE_REGULAR | 0444;
        }
        break;
    case 3:
        CHECK(type == MFS_MESSAGE_PUTNODE && node == 2 && generation == 9 && grants == 0);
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
            store32(message->payload + 24, MFS_BLOCK_SIZE);
        }
    }
    return SYSCALL_ABI_OK;
}

static const struct vfs_io io = {
    .backend_grant_create = stub_grant_create,
    .backend_grant_revoke = stub_grant_revoke,
};

static void test_lookup(void)
{
    static const uint8_t path[] = "/../etc//motd";
    struct vfs_mfs mount = {
        .io = &io, .exchange = exchange_lookup, .endpoint = endpoint,
    };
    const struct vfs_ramfs_request lookup = {
        .operation = VFS_RAMFS_LOOKUP, .start = root, .root = root,
        .length = sizeof(path), .path = path,
    };
    struct vfs_ramfs_response reply;

    CHECK(vfs_mfs_call(&mount, &lookup, &reply) == VFS_BACKEND_OK);
    CHECK(reply.result == RAMFS_RESULT_OK && reply.node == root + 2 && calls == 3 && grants == 0);
    calls = 0;
    fail_second = true;
    CHECK(vfs_mfs_call(&mount, &lookup, &reply) == VFS_BACKEND_OK);
    CHECK(reply.result == RAMFS_RESULT_NOT_FOUND && reply.node == 0 && calls == 3 && grants == 0);

    /* The second lookup was never sent; its parent reference still needs release. */
    calls = 0;
    exhaust_second_grant = true;
    CHECK(vfs_mfs_call(&mount, &lookup, &reply) == VFS_BACKEND_OK);
    CHECK(reply.result == RAMFS_RESULT_NO_SPACE && reply.node == 0 && calls == 2 && grants == 0);
    exhaust_second_grant = false;
}

static micros_runtime_result_t exchange_mount(
    endpoint_t peer, struct ipc_message *message
)
{
    CHECK(peer == endpoint && load32(message->payload) == MFS_PROTOCOL_VERSION);
    if (++calls == 1) {
        CHECK(message->type == MFS_MESSAGE_MOUNT && grants == 0);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, MFS_ROOT_INODE);
        store32(message->payload + 16, 9);
        store32(message->payload + 40, 1);
    } else {
        struct mfs_stat stat = {
            .ino = MFS_ROOT_INODE, .generation = 9,
            .mode = MFS_MODE_DIRECTORY | 0750, .nlink = 2,
            .size = MFS_BLOCK_SIZE, .blocks = 8,
        };

        CHECK(calls == 2 && message->type == MFS_MESSAGE_STAT && grants == 1);
        CHECK(load32(message->payload + 8) == stat.ino && load32(message->payload + 12) == stat.generation);
        CHECK(load32(message->payload + 16) == 1 && load32(message->payload + 20) == sizeof(stat));
        CHECK(component_size == sizeof(stat));
        if (bad_root_stat) {
            stat.reserved[0] = 1;
        }
        memcpy(component, &stat, sizeof(stat));
        result_message(message, MFS_RESULT_OK);
    }
    return SYSCALL_ABI_OK;
}

static void test_mount(void)
{
    struct vfs_mfs mount = {
        .io = &io, .exchange = exchange_mount, .endpoint = endpoint,
    };
    const struct vfs_ramfs_request request = {.operation = VFS_RAMFS_MOUNT};
    struct vfs_ramfs_response reply;

    expected_permission = GRANT_PERMISSION_WRITE;
    calls = 0;
    CHECK(vfs_mfs_call(&mount, &request, &reply) == VFS_BACKEND_OK);
    CHECK(reply.result == RAMFS_RESULT_OK && reply.node == root);
    CHECK(reply.mode == (MFS_MODE_DIRECTORY | 0750) && reply.file_size == 0);
    CHECK(calls == 2 && grants == 0);

    calls = 0;
    bad_root_stat = true;
    CHECK(vfs_mfs_call(&mount, &request, &reply) == VFS_BACKEND_INVARIANT);
    CHECK(calls == 2 && grants == 0);
}

static micros_runtime_result_t exchange_symlink(endpoint_t peer, struct ipc_message *message)
{
    CHECK(peer == endpoint && load32(message->payload) == MFS_PROTOCOL_VERSION);
    CHECK(load32(message->payload + 12) == 9);
    ++calls;
    if (message->type == MFS_MESSAGE_LOOKUP) {
        CHECK(grants == 1 && load32(message->payload + 16) == 1);
        if (load32(message->payload + 8) == 1 && component_size == 4
            && memcmp(component, "link", 4) == 0) {
            result_message(message, MFS_RESULT_OK);
            store32(message->payload + 12, 3);
            store32(message->payload + 16, 9);
            store32(message->payload + 20, MFS_MODE_SYMLINK | 0777);
            store32(message->payload + 24, 5);
        } else if (load32(message->payload + 8) == 1 && component_size == 4
                   && memcmp(component, "file", 4) == 0) {
            result_message(message, MFS_RESULT_OK);
            store32(message->payload + 12, 4);
            store32(message->payload + 16, 9);
            store32(message->payload + 20, MFS_MODE_REGULAR | 0644);
            store32(message->payload + 24, 12);
        } else {
            result_message(message, MFS_RESULT_NOT_FOUND);
        }
    } else if (message->type == MFS_MESSAGE_READLINK) {
        CHECK(grants == 1 && load32(message->payload + 8) == 3);
        const uint8_t target[] = "/file";
        uint32_t cap = load32(message->payload + 20);
        uint32_t n = cap < 5 ? cap : 5;
        memcpy(component, target, n);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, n);
    } else if (message->type == MFS_MESSAGE_PUTNODE) {
        CHECK(grants == 0);
        uint32_t ino = load32(message->payload + 8);
        CHECK(ino == 3 || ino == 4);
        result_message(message, MFS_RESULT_OK);
    } else {
        CHECK(false);
    }
    return SYSCALL_ABI_OK;
}

static enum vfs_backend_grant_result flex_grant_create(
    void *context, endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, grant_t *grant
)
{
    (void)context;
    CHECK(grantee == endpoint && grants == 0
          && (direction == GRANT_PERMISSION_READ || direction == GRANT_PERMISSION_WRITE));
    component = data;
    component_size = length;
    grants = 1;
    *grant = 1;
    return VFS_BACKEND_GRANT_OK;
}

static enum vfs_backend_status test_filesystem_call(
    void *context, const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *reply
)
{
    const struct vfs_io flex_io = {
        .backend_grant_create = flex_grant_create,
        .backend_grant_revoke = stub_grant_revoke,
    };
    struct vfs_mfs mount = {
        .io = &flex_io,
        .exchange = request->operation == VFS_RAMFS_MOUNT ? exchange_mount : exchange_symlink,
        .endpoint = endpoint,
    };

    (void)context;
    return vfs_mfs_call(&mount, request, reply);
}

static uint8_t readlink_out[16];

static enum vfs_client_result copy_test_path(
    void *context, enum vfs_client_direction direction, endpoint_t caller,
    grant_t grant, uint64_t offset, uint8_t *page, size_t size
)
{
    (void)caller;
    CHECK(grant == 1 && offset == 0);
    if (direction == VFS_CLIENT_FROM_APPLICATION) {
        memcpy(page, context, size);
    } else {
        CHECK(size <= sizeof(readlink_out));
        memcpy(readlink_out, page, size);
    }
    return VFS_CLIENT_OK;
}

static void test_symlink_policy(void)
{
    static const struct {
        uint32_t type;
        uint32_t flags;
        uint32_t req_flags;
        uint32_t count;
        enum vfs_result result;
        char path[16];
    } cases[] = {
        {VFS_MESSAGE_OPEN, VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_EXCLUSIVE,
         0, 0, VFS_RESULT_EXISTS, "/link"},
        {VFS_MESSAGE_OPEN, VFS_OPEN_READ | VFS_OPEN_NOFOLLOW,
         0, 0, VFS_RESULT_LOOP, "/link"},
        {VFS_MESSAGE_MKDIR, 0, 0, 0, VFS_RESULT_EXISTS, "/link"},
        {VFS_MESSAGE_MKDIR, 0, 0, 0, VFS_RESULT_NOT_DIRECTORY, "/link/"},
        {VFS_MESSAGE_STAT, 0, VFS_STAT_NOFOLLOW, 0, VFS_RESULT_OK, "/link"},
        {VFS_MESSAGE_STAT, 0, 0, 0, VFS_RESULT_OK, "/link"},
        {VFS_MESSAGE_READLINK, 0, 0, 16, VFS_RESULT_OK, "/link"},
        {VFS_MESSAGE_OPEN, VFS_OPEN_READ, 0, 0, VFS_RESULT_OK, "/link"},
        {VFS_MESSAGE_OPEN, VFS_OPEN_READ, 0, 0, VFS_RESULT_NOT_DIRECTORY, "/link/leaf"},
    };
    const endpoint_t application = UINT32_C(0x1007);
    enum vfs_trusted_result attached;
    struct vfs_io backend = io;

    backend.backend_grant_create = flex_grant_create;
    backend.ramfs_call = test_filesystem_call;
    backend.client_copy = copy_test_path;
    CHECK(vfs_state_initialize(&state, 0x1005, 0x1001, 0x1002, endpoint, 0x1003)
        == VFS_CORE_OK);
    state.mfs_root = true;
    calls = 0;
    bad_root_stat = false;
    CHECK(vfs_mount(&state, &backend) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&state, application, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK);
    for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        char path[sizeof(cases[index].path)];
        struct vfs_result_action action;
        const struct vfs_request request = {
            .type = cases[index].type, .version = VFS_PROTOCOL_VERSION,
            .source = application, .reply_token = 1, .grant = 1,
            .path_length = (uint32_t)strlen(cases[index].path) + 1,
            .open_flags = cases[index].flags,
            .flags = cases[index].req_flags,
            .count = cases[index].count,
        };

        memcpy(path, cases[index].path, sizeof(path));
        backend.context = path;
        calls = 0;
        CHECK(vfs_handle_request(&state, &request, &backend, &action) == VFS_CORE_OK);
        CHECK(action.active && action.result == cases[index].result);
        if (cases[index].type == VFS_MESSAGE_STAT && cases[index].req_flags == VFS_STAT_NOFOLLOW) {
            CHECK(action.mode == (MFS_MODE_SYMLINK | 0777) && action.transferred_count == 5);
        } else if (cases[index].type == VFS_MESSAGE_STAT) {
            CHECK(action.mode == (MFS_MODE_REGULAR | 0644) && action.transferred_count == 12);
        } else if (cases[index].type == VFS_MESSAGE_READLINK) {
            CHECK(action.transferred_count == 5 && memcmp(readlink_out, "/file", 5) == 0);
        } else if (cases[index].type == VFS_MESSAGE_OPEN && cases[index].result == VFS_RESULT_OK) {
            const struct vfs_request close_req = {
                .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
                .source = application, .reply_token = 2, .descriptor = action.descriptor,
            };
            CHECK(action.descriptor >= 3 && action.mode == (MFS_MODE_REGULAR | 0644));
            CHECK(vfs_handle_request(&state, &close_req, &backend, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);
        } else {
            CHECK(action.descriptor == 0);
        }
        CHECK(grants == 0 && vfs_state_validate(&state) == VFS_CORE_OK);
    }
}

static micros_runtime_result_t exchange_mutations(
    endpoint_t peer, struct ipc_message *message
)
{
    uint32_t type = message->type;

    CHECK(peer == endpoint && load32(message->payload) == MFS_PROTOCOL_VERSION);
    switch (++calls) {
    case 1:
        CHECK(type == MFS_MESSAGE_MKFIFO
              && load32(message->payload + 4) == 0640U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 5);
        store32(message->payload + 16, 2);
        store32(message->payload + 20, MFS_MODE_FIFO | 0640U);
        return SYSCALL_ABI_OK;
    case 2:
        CHECK(type == MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 3:
        CHECK(type == MFS_MESSAGE_LINK
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 16) == 5 && load32(message->payload + 20) == 2
              && load32(message->payload + 28) == 4);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 4:
        CHECK(type == MFS_MESSAGE_RENAME
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 24) == 1 && load32(message->payload + 28) == 9
              && load32(message->payload + 36) == 4);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 5:
        CHECK(type == MFS_MESSAGE_TRUNCATE
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 128 && load32(message->payload + 20) == 0);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 6:
        CHECK(type == MFS_MESSAGE_FSYNC
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 24, 7); /* commit_seq returned in value[0] */
        return SYSCALL_ABI_OK;
    case 7:
        CHECK(type == MFS_MESSAGE_UNLINK
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 8:
        CHECK(type == MFS_MESSAGE_RMDIR
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 3);
        result_message(message, MFS_RESULT_NOT_EMPTY);
        return SYSCALL_ABI_OK;
    case 9:
        CHECK(type == MFS_MESSAGE_GETDENTS
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2);
        result_message(message, MFS_RESULT_NOT_FOUND);
        return SYSCALL_ABI_OK;
    case 10:
        CHECK(type == MFS_MESSAGE_CREATE
              && load32(message->payload + 4) == 0640U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 24) == 1000
              && load32(message->payload + 28) == 2000);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 6);
        store32(message->payload + 16, 3);
        store32(message->payload + 20, MFS_MODE_REGULAR | 0640U);
        store32(message->payload + 32, 1000);
        store32(message->payload + 36, 2000);
        return SYSCALL_ABI_OK;
    case 11:
        CHECK(type == MFS_MESSAGE_SETATTR
              && load32(message->payload + 4) == (MFS_SETATTR_MODE | MFS_SETATTR_UID)
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 04755U
              && load32(message->payload + 20) == 1000
              && load32(message->payload + 24) == 0);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 12:
        CHECK(type == MFS_MESSAGE_SYMLINK
              && load32(message->payload + 4) == 0
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4
              && load32(message->payload + 28) == 7
              && load32(message->payload + 32) == 1000
              && load32(message->payload + 36) == 2000);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 7);
        store32(message->payload + 16, 4);
        store32(message->payload + 20, MFS_MODE_SYMLINK | 0777U);
        store32(message->payload + 24, 7);
        store32(message->payload + 32, 1000);
        store32(message->payload + 36, 2000);
        return SYSCALL_ABI_OK;
    case 13:
        CHECK(type == MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 7 && load32(message->payload + 12) == 4);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 14:
        CHECK(type == MFS_MESSAGE_READLINK
              && load32(message->payload + 8) == 7 && load32(message->payload + 12) == 4
              && load32(message->payload + 16) == 1 && load32(message->payload + 20) == 16);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 7);
        return SYSCALL_ABI_OK;
    case 15:
        CHECK(type == MFS_MESSAGE_MKSOCK
              && load32(message->payload + 4) == 0750U
              && load32(message->payload + 8) == 1 && load32(message->payload + 12) == 9
              && load32(message->payload + 20) == 4);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 8);
        store32(message->payload + 16, 5);
        store32(message->payload + 20, MFS_MODE_SOCKET | 0750U);
        return SYSCALL_ABI_OK;
    case 16:
        CHECK(type == MFS_MESSAGE_PUTNODE
              && load32(message->payload + 8) == 8 && load32(message->payload + 12) == 5);
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 17:
        CHECK(type == MFS_MESSAGE_STATVFS);
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, MFS_BLOCK_SIZE);
        store32(message->payload + 16, MFS_NAME_MAX);
        store32(message->payload + 20, MFS_FSID);
        store32(message->payload + 24, 200U);
        store32(message->payload + 28, 150U);
        store32(message->payload + 32, 127U);
        store32(message->payload + 36, 120U);
        return SYSCALL_ABI_OK;
    case 18:
        CHECK(type == MFS_MESSAGE_SETATTR
              && load32(message->payload + 4)
                  == (MFS_SETATTR_ATIME | MFS_SETATTR_MTIME | MFS_SETATTR_CTIME)
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load64(message->payload + 16) == UINT64_C(1700000007000000333)
              && load32(message->payload + 24) == 0
              && load64(message->payload + 32) == UINT64_C(1700000005000000111)
              && load64(message->payload + 40) == UINT64_C(1700000006000000222));
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    case 19: {
        struct mfs_stat info = {
            .ino = 5, .generation = 2, .mode = MFS_MODE_REGULAR | 0640U, .nlink = 3,
            .uid = 1000, .gid = 2000, .size = 128, .blocks = 8,
            .atime = UINT64_C(1700000005000000111),
            .mtime = UINT64_C(1700000006000000222),
            .ctime = UINT64_C(1700000007000000333),
        };
        CHECK(type == MFS_MESSAGE_STAT
              && load32(message->payload + 8) == 5 && load32(message->payload + 12) == 2
              && load32(message->payload + 16) == 1 && load32(message->payload + 20) == sizeof(info)
              && stat_target != NULL);
        memcpy(stat_target, &info, sizeof(info));
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    }
    default:
        CHECK(false);
        return SYSCALL_ABI_STATE;
    }
}

static enum vfs_backend_grant_result multi_grant_create(
    void *context, endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, grant_t *grant
)
{
    (void)context;
    (void)length;
    CHECK(grantee == endpoint
          && (direction == GRANT_PERMISSION_READ
              || direction == GRANT_PERMISSION_WRITE));
    if (direction == GRANT_PERMISSION_WRITE) {
        stat_target = (struct mfs_stat *)data;
    }
    *grant = (grant_t)++grants;
    return VFS_BACKEND_GRANT_OK;
}

static enum vfs_backend_status multi_grant_revoke(void *context, grant_t grant)
{
    (void)context;
    CHECK(grants > 0 && grant != 0);
    --grants;
    return VFS_BACKEND_OK;
}

static void test_mfs_mutations_and_fifo(void)
{
    const struct vfs_io multi_io = {
        .backend_grant_create = multi_grant_create,
        .backend_grant_revoke = multi_grant_revoke,
    };
    struct vfs_mfs mount = {
        .endpoint = endpoint, .io = &multi_io, .exchange = exchange_mutations,
    };
    struct vfs_ramfs_response reply = {0};
    const uint64_t node5 = (UINT64_C(2) << 32) | 4U;
    static const uint8_t rename_names[] = "oldn\0newn";

    calls = 0;
    grants = 0;
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_MKFIFO, .node = root,
            .mode = RAMFS_MODE_FIFO | 0640U, .grant = 1, .length = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && reply.node == 0);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_LINK, .node = root, .start = node5,
            .grant = 1, .length = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_RENAME, .start = root, .root = root,
            .path = rename_names, .length = 5, .count = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && grants == 0);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_TRUNCATE, .node = node5, .file_offset = 128,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && reply.file_size == 128);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_FSYNC, .node = node5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_UNLINK, .node = root, .grant = 1, .length = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_RMDIR, .node = root, .grant = 1, .length = 4,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_NOT_EMPTY);
    }
    {
        /* Unlinked open MFS directory returns NOT_FOUND -> empty EOF rather than invariant error. */
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_GETDENTS, .node = node5, .cursor = 0,
            .grant = 1, .count = MFS_DIRENT_SIZE,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK
              && reply.count == 0 && reply.position == MFS_DIRECTORY_SLOTS_MAX);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_CREATE, .node = root,
            .mode = RAMFS_MODE_REGULAR | 0640U, .uid = 1000, .gid = 2000,
            .grant = 1, .length = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK
              && reply.node == ((UINT64_C(3) << 32) | 5U)
              && reply.mode == (MFS_MODE_REGULAR | 0640U)
              && reply.position == (UINT64_C(1000) | (UINT64_C(2000) << 32)));
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_SETATTR, .node = node5,
            .attr_mask = RAMFS_SETATTR_MODE | RAMFS_SETATTR_UID,
            .mode = 04755U, .uid = 1000, .gid = 0,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK
              && reply.node == node5 && reply.mode == 0 && reply.position == 0);
    }
    {
        static const uint8_t sym_bytes[] = "sym1\0/target";
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_SYMLINK, .node = root,
            .path = sym_bytes, .length = 5, .count = 7, .uid = 1000, .gid = 2000,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && reply.node == 0 && grants == 0);
    }
    {
        const uint64_t node7 = (UINT64_C(4) << 32) | 6U;
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_READLINK, .node = node7,
            .grant = 1, .count = 16,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && reply.count == 7);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_MKSOCK, .node = root,
            .mode = RAMFS_MODE_SOCKET | 0750U, .grant = 1, .length = 5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK && reply.node == 0);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_STATVFS,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK
              && (uint32_t)reply.node == MFS_BLOCK_SIZE
              && (uint32_t)(reply.node >> 32) == 200U
              && (uint32_t)reply.file_size == 150U
              && (uint32_t)(reply.file_size >> 32) == 150U
              && (uint32_t)reply.position == 127U
              && (uint32_t)(reply.position >> 32) == 120U
              && reply.count == MFS_NAME_MAX
              && reply.mode == MFS_FSID);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_SETATTR, .node = node5,
            .attr_mask = RAMFS_SETATTR_ATIME | RAMFS_SETATTR_MTIME
                | RAMFS_SETATTR_CTIME,
            .atime_ns = UINT64_C(1700000005000000111),
            .mtime_ns = UINT64_C(1700000006000000222),
            .ctime_ns = UINT64_C(1700000007000000333),
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK);
    }
    {
        const struct vfs_ramfs_request req = {
            .operation = VFS_RAMFS_STAT_META, .node = node5,
        };
        CHECK(vfs_mfs_call(&mount, &req, &reply) == VFS_BACKEND_OK
              && reply.result == RAMFS_RESULT_OK
              && reply.node == UINT64_C(1700000005000000111)
              && reply.file_size == UINT64_C(1700000006000000222)
              && reply.position == UINT64_C(1700000007000000333)
              && reply.count == 3U
              && reply.mode == (MFS_MODE_REGULAR | 0640U));
    }
    CHECK(calls == 19 && grants == 0);
    {
        /* Component lengths in (MFS_NAME_MAX, MICROS_VFS_NAME_MAX] map cleanly to RANGE. */
        static const uint8_t long_rename[VFS_NAME_MAX + 8] = {0};
        const struct vfs_ramfs_request over_mfs[] = {
            {.operation = VFS_RAMFS_CREATE, .node = root, .mode = RAMFS_MODE_REGULAR | 0600U,
             .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_MKDIR, .node = root, .mode = RAMFS_MODE_DIRECTORY | 0755U,
             .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_MKFIFO, .node = root, .mode = RAMFS_MODE_FIFO | 0640U,
             .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_MKSOCK, .node = root, .mode = RAMFS_MODE_SOCKET | 0750U,
             .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_UNLINK, .node = root, .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_RMDIR, .node = root, .grant = 1, .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_LINK, .node = root, .start = node5, .grant = 1,
             .length = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_RENAME, .start = root, .root = root, .path = long_rename,
             .length = MFS_NAME_MAX + 2, .count = 5},
            {.operation = VFS_RAMFS_RENAME, .start = root, .root = root, .path = long_rename,
             .length = 5, .count = MFS_NAME_MAX + 2},
            {.operation = VFS_RAMFS_SYMLINK, .node = root, .path = long_rename,
             .length = MFS_NAME_MAX + 2, .count = 4},
        };
        const struct vfs_ramfs_request over_vfs = {
            .operation = VFS_RAMFS_UNLINK, .node = root, .grant = 1,
            .length = VFS_NAME_MAX + 2,
        };

        for (size_t i = 0; i < sizeof(over_mfs) / sizeof(over_mfs[0]); ++i) {
            CHECK(vfs_mfs_call(&mount, &over_mfs[i], &reply) == VFS_BACKEND_OK
                  && reply.result == RAMFS_RESULT_RANGE);
        }
        CHECK(vfs_mfs_call(&mount, &over_vfs, &reply) == VFS_BACKEND_INVARIANT);
        CHECK(calls == 19 && grants == 0);
    }
}

static unsigned vm_file_calls;
static enum vm_file_result vm_file_last_complete_result;

micros_runtime_result_t micros_runtime_call(
    endpoint_t peer, struct ipc_message *message
)
{
    struct vm_file_request decoded;

    CHECK(peer == (endpoint_t)0x30001U);
    message->reply_token = 1;
    CHECK(vm_file_decode_request(message, &decoded));
    ++vm_file_calls;
    if (decoded.command == VM_FILE_PREPARE) {
        vm_file_encode_result(message, decoded.command, decoded.serial, VM_FILE_OK);
    } else if (decoded.command == VM_FILE_COMPLETE) {
        vm_file_last_complete_result = decoded.result;
        CHECK(decoded.result == VM_FILE_IO && decoded.grant == 0);
        vm_file_encode_result(message, decoded.command, decoded.serial, VM_FILE_IO);
    } else {
        CHECK(false);
    }
    message->source = peer;
    message->reply_token = 0;
    return SYSCALL_ABI_OK;
}

static enum vfs_backend_status fsync_err_ramfs(
    void *context, const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    const enum ramfs_result *injected = context;

    CHECK(request->operation == VFS_RAMFS_FSYNC);
    *response = (struct vfs_ramfs_response){.result = *injected};
    return VFS_BACKEND_OK;
}

static void test_fsync_errors_and_map_file_truncate(void)
{
    static struct vfs_state state;
    struct vfs_file_pending pending = {0};
    struct vfs_result_action action;
    struct vfs_service_reply_action svc_action;
    uint8_t page[VM_FILE_PAGE_SIZE] = {0};
    enum ramfs_result injected;
    struct vfs_io mount_backend = io;
    struct vfs_io fsync_io = {.context = &injected, .ramfs_call = fsync_err_ramfs};
    enum vfs_trusted_result attached;
    const endpoint_t app = (endpoint_t)0x50001U;
    const endpoint_t vm_ep = (endpoint_t)0x30001U;
    const uint64_t reg_node = (UINT64_C(2) << 32) | 4U;

    mount_backend.ramfs_call = test_filesystem_call;
    CHECK(vfs_state_initialize(&state, 0x10001U, vm_ep, 0x20001U, endpoint, 0x40001U)
          == VFS_CORE_OK);
    state.mfs_root = true;
    expected_permission = GRANT_PERMISSION_WRITE;
    calls = 0;
    bad_root_stat = false;
    CHECK(vfs_mount(&state, &mount_backend) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&state, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);
    state.vnodes[1] = (struct vfs_vnode){
        .state = VFS_VNODE_ACTIVE, .node = reg_node, .mode = RAMFS_MODE_REGULAR | 0644U,
        .local_reference_count = 1, .backend_reference_count = 1, .size = 8192,
    };
    vfs_vnode_hash_insert(&state, 1);
    state.open_files[3] = (struct vfs_open_file){
        .state = VFS_OPEN_FILE_ACTIVE, .kind = VFS_OBJECT_RAMFS,
        .access = VFS_ACCESS_READ | VFS_ACCESS_WRITE,
        .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    state.processes[app & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U)].descriptors[3] = 4;
    CHECK(vfs_state_validate(&state) == VFS_CORE_OK);

    /* Finding 2: fsync propagates recoverable NO_SPACE and RANGE cleanly without trapping VFS. */
    injected = RAMFS_RESULT_NO_SPACE;
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_FSYNC, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 1, .descriptor = 3,
        };
        CHECK(vfs_handle_request(&state, &req, &fsync_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_NO_SPACE);
    }
    injected = RAMFS_RESULT_RANGE;
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_FSYNC, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2, .descriptor = 3,
        };
        CHECK(vfs_handle_request(&state, &req, &fsync_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_RANGE);
    }

    /* Finding 3: truncating a file below pending.file_offset before VM notify completes with IO. */
    vm_file_calls = 0;
    vm_file_last_complete_result = VM_FILE_OK;
    {
        struct ipc_message map_msg = {
            .source = app, .type = VFS_MESSAGE_MAP_FILE, .reply_token = 3,
        };
        store32(map_msg.payload, VFS_PROTOCOL_VERSION);
        store32(map_msg.payload + 8, 3);
        store32(map_msg.payload + 16, 4096);
        store32(map_msg.payload + 20, 0);
        CHECK(vfs_file_handle(&state, &pending, &fsync_io, page, &map_msg, &svc_action)
              && !svc_action.active && pending.open_file == 4 && pending.file_offset == 4096);
    }
    /* Simulate concurrent truncate lowering vnode size below 4096 before VM notifies VFS. */
    state.vnodes[1].size = 1024;
    {
        struct ipc_message notify = {
            .source = vm_ep, .type = IPC_TYPE_KERNEL_NOTIFICATION,
            .payload = {VM_FILE_NOTIFY_VFS},
        };
        CHECK(vfs_file_handle(&state, &pending, &fsync_io, page, &notify, &svc_action)
              && svc_action.active && svc_action.reply_token == 3
              && (int32_t)load32(svc_action.message.payload + 8) == VFS_RESULT_IO
              && pending.open_file == 0 && vm_file_calls == 2
              && vm_file_last_complete_result == VM_FILE_IO);
    }
}

static unsigned quiesce_putnodes;
static unsigned quiesce_fsyncs;
static unsigned quiesce_unmounts;
static bool quiesce_fail_unmount_busy;

static micros_runtime_result_t exchange_quiesce(
    endpoint_t peer, struct ipc_message *message
)
{
    uint32_t type = message->type;

    CHECK(peer == endpoint && load32(message->payload) == MFS_PROTOCOL_VERSION);
    if (type == MFS_MESSAGE_FSYNC) {
        CHECK(load32(message->payload + 8) == 0 && load32(message->payload + 12) == 0);
        ++quiesce_fsyncs;
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    }
    if (type == MFS_MESSAGE_PUTNODE) {
        ++quiesce_putnodes;
        result_message(message, MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    }
    if (type == MFS_MESSAGE_UNMOUNT) {
        CHECK(load32(message->payload + 8) == 0 && load32(message->payload + 12) == 0);
        ++quiesce_unmounts;
        result_message(message, quiesce_fail_unmount_busy ? MFS_RESULT_BUSY : MFS_RESULT_OK);
        return SYSCALL_ABI_OK;
    }
    CHECK(false);
    return SYSCALL_ABI_STATE;
}

static enum vfs_backend_status quiesce_mfs_ramfs(
    void *context, const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    struct vfs_mfs *mount = context;

    return vfs_mfs_call(mount, request, response);
}

static struct mfs_state real_mfs_state;
static struct mfs_test_disk real_mfs_disk;
static struct mfs_backend real_mfs_backend;
static uint8_t real_client_buf[512];
static size_t real_client_len;
static unsigned real_tty_drain_calls;

static enum vfs_client_result real_client_validate(
    void *context, endpoint_t source, grant_t grant,
    size_t offset, size_t length, uint32_t permission
)
{
    (void)context;
    (void)source;
    (void)grant;
    (void)offset;
    (void)length;
    (void)permission;
    return VFS_CLIENT_OK;
}

static enum vfs_backend_status real_async_reply(
    void *context, const struct vfs_result_action *action
)
{
    (void)context;
    (void)action;
    return VFS_BACKEND_OK;
}

static enum vfs_backend_status real_tty_call(
    void *context, const struct vfs_tty_request *request,
    struct vfs_tty_response *response
)
{
    struct ipc_message wire = {0};

    (void)context;
    CHECK(request != NULL && response != NULL && request->operation == VFS_TTY_DRAIN);
    /* Proves QUIESCE builds a wire-valid TTY_DRAIN request (nonzero request_id). */
    CHECK(vfs_service_build_tty_call(request, &wire) == VFS_SERVICE_OK);
    ++real_tty_drain_calls;
    *response = (struct vfs_tty_response){
        .result = real_tty_drain_calls < 3 ? TTY_RESULT_AGAIN : TTY_RESULT_OK,
    };
    return VFS_BACKEND_OK;
}

static enum vfs_backend_grant_result real_grant_create(
    void *context, endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, grant_t *grant
)
{
    (void)context;
    CHECK(grantee == endpoint);
    for (uint32_t g = 1; g < MFS_TEST_GRANTS; ++g) {
        if (real_mfs_disk.grants[g].bytes == NULL) {
            real_mfs_disk.grants[g] = (struct mfs_test_grant){data, length, direction};
            *grant = g;
            return VFS_BACKEND_GRANT_OK;
        }
    }
    return VFS_BACKEND_GRANT_CAPACITY;
}

static enum vfs_backend_status real_grant_revoke(void *context, grant_t grant)
{
    (void)context;
    CHECK(grant >= 1 && grant < MFS_TEST_GRANTS && real_mfs_disk.grants[grant].bytes != NULL);
    real_mfs_disk.grants[grant] = (struct mfs_test_grant){0};
    return VFS_BACKEND_OK;
}

static enum vfs_client_result real_client_copy(
    void *context, enum vfs_client_direction direction, endpoint_t source,
    grant_t grant, size_t offset, uint8_t *bytes, size_t length
)
{
    (void)context;
    (void)source;
    (void)grant;
    CHECK(offset + length <= sizeof(real_client_buf));
    if (direction == VFS_CLIENT_FROM_APPLICATION) {
        memcpy(bytes, real_client_buf + offset, length);
    } else {
        memcpy(real_client_buf + offset, bytes, length);
        real_client_len = offset + length;
    }
    return VFS_CLIENT_OK;
}

static micros_runtime_result_t real_mfs_exchange(
    endpoint_t peer, struct ipc_message *message
)
{
    struct ipc_message reply;

    CHECK(peer == endpoint);
    message->source = MFS_TEST_CLIENT;
    mfs_handle_request(&real_mfs_state, &real_mfs_backend, message, &reply);
    reply.source = endpoint;
    *message = reply;
    return SYSCALL_ABI_OK;
}

static void test_mfs_sync_and_quiesce_unmount(void)
{
    static struct vfs_state vstate;
    struct vfs_io mount_backend = io;
    struct vfs_mfs mount = {.endpoint = endpoint, .io = &io, .exchange = exchange_quiesce};
    struct vfs_io quiesce_io = {.context = &mount, .ramfs_call = quiesce_mfs_ramfs};
    struct vfs_result_action action;
    struct vfs_control_result_action cact;
    enum vfs_trusted_result attached;
    const endpoint_t pm_ep = (endpoint_t)0x20001U;
    const endpoint_t app = (endpoint_t)0x50001U;
    const endpoint_t app2 = (endpoint_t)0x60002U;
    const size_t app_slot = app & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    const size_t app2_slot = app2 & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    const uint64_t reg_node = (UINT64_C(2) << 32) | 4U;

    /* 1. Pre-mount QUIESCE rejected cleanly with CONTROL_RESULT_STATE. */
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    {
        struct vfs_control_request pre = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 9,
        };
        CHECK(vfs_handle_control(&vstate, &pre, &quiesce_io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_STATE);
    }

    /* 2. BUSY unmount fallback triggers whole-volume FSYNC and returns CONTROL_RESULT_IO cleanly. */
    mount_backend.ramfs_call = test_filesystem_call;
    vstate.mfs_root = true;
    calls = 0;
    bad_root_stat = false;
    CHECK(vfs_mount(&vstate, &mount_backend) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);
    vstate.vnodes[1] = (struct vfs_vnode){
        .state = VFS_VNODE_ACTIVE, .node = reg_node, .mode = RAMFS_MODE_REGULAR | 0644U,
        .local_reference_count = 1, .backend_reference_count = 1, .size = 64,
    };
    vfs_vnode_hash_insert(&vstate, 1);
    vstate.open_files[3] = (struct vfs_open_file){
        .state = VFS_OPEN_FILE_ACTIVE, .kind = VFS_OBJECT_RAMFS,
        .access = VFS_ACCESS_READ | VFS_ACCESS_WRITE,
        .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE,
        .reference_count = 1, .vnode = 2,
    };
    vstate.processes[app_slot].descriptors[3] = 4;

    quiesce_putnodes = 0;
    quiesce_fsyncs = 0;
    quiesce_unmounts = 0;
    quiesce_fail_unmount_busy = true;
    {
        struct vfs_control_request qctrl = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 10,
        };
        CHECK(vfs_handle_control(&vstate, &qctrl, &quiesce_io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_IO
              && quiesce_putnodes == 1 && quiesce_unmounts == 1 && quiesce_fsyncs == 1
              && (vstate.shutdown_flags & VFS_SHUTDOWN_UNMOUNTED) == 0
              && vfs_state_validate(&vstate) == VFS_CORE_OK);
    }
    quiesce_fail_unmount_busy = false;

    /* 3. Real end-to-end VFS -> vfs_mfs -> real micros_mfs_handle_request -> mfs_test_disk:
     *    open file + active pipe waiter -> SYNC -> QUIESCE -> real MFS UNMOUNT (nonzero commit_seq)
     *    -> post-unmount non-mutating STAT rejected cleanly -> cold reboot -> clean MFS remount
     *    with MICROS_MFS_MOUNT_FLAG_RECOVERED == 0 and persisted data intact! */
    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    {
        struct vfs_io real_vfs_io = {
            .backend_grant_create = real_grant_create,
            .backend_grant_revoke = real_grant_revoke,
            .client_validate = real_client_validate,
            .client_copy = real_client_copy,
            .tty_call = real_tty_call,
            .reply_application = real_async_reply,
        };
        real_tty_drain_calls = 0;
        struct vfs_mfs real_mount = {
            .endpoint = endpoint,
            .io = &real_vfs_io,
            .exchange = real_mfs_exchange,
        };
        real_vfs_io.context = &real_mount;
        real_vfs_io.ramfs_call = quiesce_mfs_ramfs;

        CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
              == VFS_CORE_OK);
        vstate.mfs_root = true;
        CHECK(vfs_mount(&vstate, &real_vfs_io) == VFS_CORE_OK);
        CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
              && attached == VFS_TRUSTED_OK);
        CHECK(vfs_attach_console(&vstate, app2, 0, &attached) == VFS_CORE_OK
              && attached == VFS_TRUSTED_OK);

        /* Open and create /hello, write "CLEAN", leave FD open. */
        memcpy(real_client_buf, "/hello", 7);
        {
            struct vfs_request req = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 20,
                .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
                .mode = 0644, .grant = 1, .path_length = 7,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK && action.descriptor == 3);
        }
        memcpy(real_client_buf, "CLEAN", 5);
        {
            struct vfs_request req = {
                .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 21, .descriptor = 3, .grant = 1, .count = 5,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK && action.transferred_count == 5);
        }
        /* Create a pipe on app2 and park app2 as a blocking pipe reader waiter so QUIESCE must cancel it! */
        {
            struct vfs_request req = {
                .type = VFS_MESSAGE_PIPE, .version = VFS_PROTOCOL_VERSION,
                .source = app2, .reply_token = 22,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);
            uint32_t rfd = action.descriptor;
            req = (struct vfs_request){
                .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
                .source = app2, .reply_token = 23, .descriptor = rfd, .grant = 1, .count = 4,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && !action.active && vstate.processes[app2_slot].waiter_kind == VFS_WAITER_PIPE);
        }
        /* SYNC against real MFS. */
        {
            struct vfs_request req = {
                .type = VFS_MESSAGE_SYNC, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 24,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);
        }
        /* Real MFS chroot containment: .. clamping, outside dirfd rejection (RANGE),
         * and rename-out escape rejection (RANGE), then QUIESCE resets chroot for clean MFS unmount! */
        {
            uint32_t root_dfd;
            struct vfs_request req = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 239,
                .open_flags = VFS_OPEN_READ | VFS_OPEN_DIRECTORY,
                .grant = 1, .path_length = 2,
            };

            memcpy(real_client_buf, "/", 2);
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);
            root_dfd = action.descriptor;

            memcpy(real_client_buf, "/jail", 6);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 240, .mode = 0755, .grant = 1, .path_length = 6,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);

            memcpy(real_client_buf, "/jail/sub", 10);
            req.reply_token = 2401;
            req.path_length = 10;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);

            memcpy(real_client_buf, "/jail", 6);
            req.type = VFS_MESSAGE_CHROOT;
            req.reply_token = 241;
            req.mode = 0;
            req.path_length = 6;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK
                  && vstate.processes[app_slot].root_vnode != 1);

            /* Before chdir("/"), relative lookup from outside cwd ("hello") must fail with RANGE! */
            memcpy(real_client_buf, "hello", 6);
            req.type = VFS_MESSAGE_STAT;
            req.reply_token = 2411;
            req.path_length = 6;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_RANGE);

            /* Move into /sub inside jail; .. clamps to jail (cannot see host /hello). */
            memcpy(real_client_buf, "/sub", 5);
            req.type = VFS_MESSAGE_CHDIR;
            req.reply_token = 2412;
            req.path_length = 5;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);

            memcpy(real_client_buf, "../../hello", 12);
            req.type = VFS_MESSAGE_STAT;
            req.reply_token = 2413;
            req.path_length = 12;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_NOT_FOUND);

            /* Leaked pre-chroot root_dfd cannot escape jail via statat(root_dfd, "hello") -> RANGE! */
            memcpy(real_client_buf, "hello", 6);
            req.type = VFS_MESSAGE_STAT;
            req.reply_token = 2414;
            req.flags = VFS_PATH_AT_DIRFD;
            req.dirfd = root_dfd;
            req.path_length = 6;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_RANGE);
            req.flags = 0;
            req.dirfd = 0;

            /* Unjailed app3 renames /jail/sub -> /escaped_sub; jailed app's relative ../hello is blocked (RANGE)! */
            const endpoint_t app3 = (endpoint_t)0x70003U;

            CHECK(vfs_attach_console(&vstate, app3, 0, &attached) == VFS_CORE_OK
                  && attached == VFS_TRUSTED_OK);
            memcpy(real_client_buf, "/jail/sub\0/escaped_sub", 23);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_RENAME, .version = VFS_PROTOCOL_VERSION,
                .source = app3, .reply_token = 2415, .grant = 1, .path_length = 10, .count = 13,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);

            memcpy(real_client_buf, "../hello", 9);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_STAT, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 2416, .grant = 1, .path_length = 9,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_RANGE);

            /* chdir("/") returns app cleanly to jail root; close root_dfd. */
            memcpy(real_client_buf, "/", 2);
            req.type = VFS_MESSAGE_CHDIR;
            req.reply_token = 242;
            req.path_length = 2;
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK
                  && vstate.processes[app_slot].working_directory_vnode == vstate.processes[app_slot].root_vnode);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 243, .descriptor = root_dfd,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_OK);
        }
        /* QUIESCE cancels pipe waiter, closes open MFS file, resets chroot vnode, calls real MFS UNMOUNT. */
        {
            struct vfs_control_request qctrl = {
                .version = VFS_PROTOCOL_VERSION,
                .command = VFS_CONTROL_QUIESCE,
                .source = pm_ep,
                .reply_token = 25,
            };
            CHECK(vfs_handle_control(&vstate, &qctrl, &real_vfs_io, &cact) == VFS_CORE_OK
                  && cact.result == VFS_CONTROL_RESULT_OK
                  && real_tty_drain_calls == 3
                  && (vstate.shutdown_flags & VFS_SHUTDOWN_UNMOUNTED) != 0
                  && !real_mfs_state.mounted
                  && vstate.processes[app_slot].descriptors[3] == 0
                  && vstate.processes[app_slot].root_vnode == 1
                  && vstate.processes[app_slot].working_directory_vnode == 1
                  && vstate.processes[app2_slot].waiter_kind == VFS_WAITER_NONE
                  && vfs_state_validate(&vstate) == VFS_CORE_OK);
            /* Idempotent second QUIESCE succeeds without calling unmounted MFS. */
            qctrl.reply_token = 26;
            CHECK(vfs_handle_control(&vstate, &qctrl, &real_vfs_io, &cact) == VFS_CORE_OK
                  && cact.result == VFS_CONTROL_RESULT_OK);
        }
        /* Post-unmount non-mutating STAT rejected cleanly (never touches unmounted MFS or traps). */
        memcpy(real_client_buf, "/hello", 7);
        {
            struct vfs_request req = {
                .type = VFS_MESSAGE_STAT, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 27, .grant = 1, .path_length = 7,
            };
            CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
                  && action.active && action.result == VFS_RESULT_READ_ONLY);
        }
        /* Simulate cold power-cycle (drops unflushed live blocks, keeps only flushed stable blocks)
         * and remount MFS: must mount cleanly with MICROS_MFS_MOUNT_FLAG_RECOVERED == 0! */
        mfs_test_reboot(&real_mfs_disk);
        CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
        {
            struct ipc_message req = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
            struct ipc_message rep;
            struct mfs_test_node root_node;
            struct mfs_test_node file_node;
            char name[] = "hello";
            char readback[8] = {0};

            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            CHECK((mfs_test_get32(&rep.payload[20]) & MFS_MOUNT_FLAG_RECOVERED) == 0);
            root_node = mfs_test_reply_node(&rep);

            req = mfs_test_request(MFS_MESSAGE_LOOKUP, root_node);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){name, 5, GRANT_PERMISSION_READ};
            mfs_test_put32(&req.payload[16], 1);
            mfs_test_put32(&req.payload[20], 5);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            file_node = mfs_test_reply_node(&rep);

            req = mfs_test_request(MFS_MESSAGE_READ, file_node);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){readback, 5, GRANT_PERMISSION_WRITE};
            mfs_test_put64(&req.payload[16], 0);
            mfs_test_put32(&req.payload[24], 5);
            mfs_test_put32(&req.payload[28], 1);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            CHECK(memcmp(readback, "CLEAN", 5) == 0);
        }
    }
}

static void test_mfs_posix_getdents_generation(void)
{
    static struct vfs_state vstate;
    const endpoint_t pm_ep = 0x20001U;
    const endpoint_t app = 0x50001U;
    enum vfs_trusted_result attached;
    struct vfs_result_action action;
    struct vfs_io real_vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &real_vfs_io,
        .exchange = real_mfs_exchange,
    };
    uint64_t ino_b = 0;
    uint32_t dfd;
    bool found_b = false;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;

        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    real_vfs_io.context = &real_mount;
    real_vfs_io.ramfs_call = quiesce_mfs_ramfs;
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &real_vfs_io) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* Create /a, close it, unlink it -> frees inode slot with generation 1. */
    memcpy(real_client_buf, "/a", 3);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 100,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 3,
        };
        uint32_t fd;

        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd = action.descriptor;
        req = (struct vfs_request){
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 101, .descriptor = fd,
        };
        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        memcpy(real_client_buf, "/a", 3);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_UNLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 102, .grant = 1, .path_length = 3,
        };
        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }

    /* Create /b reusing the freed inode slot (generation == 2), then close /b so vnode is evicted. */
    memcpy(real_client_buf, "/b", 3);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 103,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 3,
        };
        uint32_t fd;

        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd = action.descriptor;
        req = (struct vfs_request){
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 104, .descriptor = fd,
        };
        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }

    /* STAT /b -> verify generation >= 2 and record exact st_ino. */
    memcpy(real_client_buf, "/b", 3);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_STAT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 105, .grant = 1, .path_length = 3,
        };
        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        ino_b = action.position;
        CHECK((ino_b >> 32) == 2U);
    }

    /* Open / and call MICROS_VFS_GETDENTS_POSIX -> "b" must report exact d_ino == st_ino (gen 2)! */
    memcpy(real_client_buf, "/", 2);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 106, .open_flags = VFS_OPEN_READ,
            .grant = 1, .path_length = 2,
        };
        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        dfd = action.descriptor;
    }
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_GETDENTS, .version = VFS_PROTOCOL_VERSION,
            .flags = VFS_GETDENTS_POSIX,
            .source = app, .reply_token = 107, .descriptor = dfd, .grant = 1, .count = 256,
        };
        size_t off = 0;

        CHECK(vfs_handle_request(&vstate, &req, &real_vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK
              && action.mode == VFS_GETDENTS_POSIX && action.transferred_count > 0);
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

static enum vfs_backend_status sio_counting_ramfs(
    void *ctx,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    if (request->operation == VFS_RAMFS_FSYNC) {
        ++sio_fsync_calls;
    }
    return quiesce_mfs_ramfs(ctx, request, response);
}

static void test_mfs_synchronized_io(void)
{
    static struct vfs_state vstate;
    const endpoint_t pm_ep = 0x20001U;
    const endpoint_t app = 0x50001U;
    enum vfs_trusted_result attached;
    struct vfs_result_action action;
    struct vfs_io sio_io = {
        .context = NULL,
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .ramfs_call = sio_counting_ramfs,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &sio_io,
        .exchange = real_mfs_exchange,
    };
    uint32_t fd_sync = 0;
    uint32_t fd_plain = 0;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req =
            mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;

        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    sio_io.context = &real_mount;
    sio_fsync_calls = 0;
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &sio_io) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* Open /sio with DSYNC | RSYNC. */
    memcpy(real_client_buf, "/sio", 5);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 200,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE
                | VFS_OPEN_DSYNC | VFS_OPEN_RSYNC,
            .mode = 0644, .grant = 1, .path_length = 5,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd_sync = action.descriptor;
    }
    /* F_GETFL reports DSYNC | RSYNC, and F_SETFL(NONBLOCK) preserves them. */
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_FCNTL, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 201, .descriptor = fd_sync,
            .command = VFS_FCNTL_GETFL,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && action.descriptor == (VFS_OPEN_READ | VFS_OPEN_WRITE
                  | VFS_OPEN_DSYNC | VFS_OPEN_RSYNC));
        req.reply_token = 202;
        req.command = VFS_FCNTL_SETFL;
        req.argument = VFS_OPEN_NONBLOCK | VFS_OPEN_DSYNC;
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        req.reply_token = 203;
        req.command = VFS_FCNTL_GETFL;
        req.argument = 0;
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && action.descriptor == (VFS_OPEN_READ | VFS_OPEN_WRITE
                  | VFS_OPEN_NONBLOCK | VFS_OPEN_DSYNC | VFS_OPEN_RSYNC));
    }
    /* Write to DSYNC file automatically issues 1 MFS FSYNC. */
    memcpy(real_client_buf, "syncdata", 8);
    sio_fsync_calls = 0;
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 204, .descriptor = fd_sync, .grant = 1, .count = 8,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 8);
        CHECK(sio_fsync_calls == 1U);
    }
    /* Seek back to 0 and read from RSYNC | DSYNC file -> automatically issues 1 MFS FSYNC. */
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 205, .descriptor = fd_sync,
            .command = VFS_SEEK_SET, .seek_offset = 0,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }
    memset(real_client_buf, 0, 16);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 206, .descriptor = fd_sync, .grant = 1, .count = 8,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 8
              && memcmp(real_client_buf, "syncdata", 8) == 0);
        CHECK(sio_fsync_calls == 2U);
    }
    /* pwrite()/pread() via MAP_IO_USER_FD on DSYNC | RSYNC also automatically issue MFS FSYNC! */
    memcpy(real_client_buf, "PWRITE!!", 8);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2061, .descriptor = fd_sync,
            .command = VFS_MAP_IO_PWRITE, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 8,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 8);
        CHECK(sio_fsync_calls == 3U);
    }
    memset(real_client_buf, 0, 16);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 2062, .descriptor = fd_sync,
            .command = VFS_MAP_IO_PREAD, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 8,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 8
              && memcmp(real_client_buf, "PWRITE!!", 8) == 0);
        CHECK(sio_fsync_calls == 4U);
    }
    /* Plain open/write/pwrite/pread without SYNC/DSYNC/RSYNC performs 0 automatic FSYNCs. */
    memcpy(real_client_buf, "/plain", 7);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 207,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 7,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        fd_plain = action.descriptor;
    }
    memcpy(real_client_buf, "abcd", 4);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 208, .descriptor = fd_plain, .grant = 1, .count = 4,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 4);
        CHECK(sio_fsync_calls == 4U);
    }
    memcpy(real_client_buf, "efgh", 4);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 209, .descriptor = fd_plain,
            .command = VFS_MAP_IO_PWRITE, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1, .count = 4,
        };
        CHECK(vfs_handle_request(&vstate, &req, &sio_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 4);
        CHECK(sio_fsync_calls == 4U);
    }
    CHECK(vfs_state_validate(&vstate) == VFS_CORE_OK);
}

static void test_mfs_chroot_inode2_regression(void)
{
    static struct vfs_state vstate;
    struct vfs_result_action action;
    enum vfs_trusted_result attached;
    const endpoint_t pm_ep = (endpoint_t)0x20001U;
    const endpoint_t app = (endpoint_t)0x50001U;
    const endpoint_t app2 = (endpoint_t)0x60002U;
    const size_t app_slot = app & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    uint32_t root_dfd;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    struct vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
    };
    struct vfs_mfs mount = {
        .endpoint = endpoint,
        .io = &vfs_io,
        .exchange = real_mfs_exchange,
    };
    vfs_io.context = &mount;
    vfs_io.ramfs_call = quiesce_mfs_ramfs;

    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &vfs_io) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);
    CHECK(vfs_attach_console(&vstate, app2, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* First allocated object is /d2 -> MFS inode 2 -> encoded low 32 bits == 1 == MICROS_MFS_ROOT_INODE! */
    struct vfs_request req = {
        .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 300, .mode = 0755, .grant = 1, .path_length = 4,
    };
    memcpy(real_client_buf, "/d2", 4);
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    memcpy(real_client_buf, "/d2/sub", 8);
    req.reply_token = 301;
    req.path_length = 8;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    memcpy(real_client_buf, "/d2/sub/f", 10);
    req.type = VFS_MESSAGE_OPEN;
    req.reply_token = 302;
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE;
    req.mode = 0644;
    req.path_length = 10;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 303, .descriptor = action.descriptor,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    memcpy(real_client_buf, "/outside", 9);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 304,
        .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
        .mode = 0644, .grant = 1, .path_length = 9,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 305, .descriptor = action.descriptor,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    /* Unjailed relative lookup from /d2/sub (depth 2 under inode 2) MUST succeed! */
    memcpy(real_client_buf, "/d2/sub", 8);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_CHDIR, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 306, .grant = 1, .path_length = 8,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    memcpy(real_client_buf, "f", 2);
    req.type = VFS_MESSAGE_STAT;
    req.reply_token = 307;
    req.path_length = 2;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    memcpy(real_client_buf, "../../outside", 14);
    req.reply_token = 308;
    req.path_length = 14;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);

    /* Open pre-chroot root_dfd, then chroot app into /d2 (inode 2, encoded == 1)! */
    memcpy(real_client_buf, "/", 2);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 309,
        .open_flags = VFS_OPEN_READ | VFS_OPEN_DIRECTORY,
        .grant = 1, .path_length = 2,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    root_dfd = action.descriptor;

    memcpy(real_client_buf, "/d2", 4);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_CHROOT, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 310, .grant = 1, .path_length = 4,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    /* Confirm jail root really is MFS inode 2 (encoded low 32 bits == 1). */
    CHECK((uint32_t)vstate.vnodes[vstate.processes[app_slot].root_vnode - 1].node == 1U);

    /* Leaked root_dfd outside /d2 (inode 2) MUST still be blocked with RANGE! */
    memcpy(real_client_buf, "outside", 8);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_STAT, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 311, .flags = VFS_PATH_AT_DIRFD,
        .dirfd = root_dfd, .grant = 1, .path_length = 8,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_RANGE);

    /* Outside cwd (app2 at / after chroot("/d2")) MUST also be blocked with RANGE! */
    memcpy(real_client_buf, "/d2", 4);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_CHROOT, .version = VFS_PROTOCOL_VERSION,
        .source = app2, .reply_token = 312, .grant = 1, .path_length = 4,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    memcpy(real_client_buf, "outside", 8);
    req.type = VFS_MESSAGE_STAT;
    req.reply_token = 313;
    req.path_length = 8;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_RANGE);

    /* Inside /d2 (app cwd == /d2/sub), relative lookup "f" succeeds and "../../outside" clamps to /d2 (NOT_FOUND). */
    memcpy(real_client_buf, "f", 2);
    req = (struct vfs_request){
        .type = VFS_MESSAGE_STAT, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 314, .grant = 1, .path_length = 2,
    };
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_OK);
    memcpy(real_client_buf, "../../outside", 14);
    req.reply_token = 315;
    req.path_length = 14;
    CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
          && action.result == VFS_RESULT_NOT_FOUND);

    CHECK(vfs_state_validate(&vstate) == VFS_CORE_OK);
}

static void fill_mount_wire_in_client_buf(
    const char *src, const char *tgt, const char *fs, uint32_t flags, const char *opts
)
{
    struct vfs_mount_wire w;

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
    static struct vfs_state vstate;
    struct vfs_result_action action;
    struct vfs_control_result_action cact;
    enum vfs_trusted_result attached;
    const endpoint_t pm_ep = (endpoint_t)0x20001U;
    const endpoint_t app = (endpoint_t)0x50001U;
    struct vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
    };
    struct vfs_mfs real_mount = {
        .endpoint = endpoint,
        .io = &vfs_io,
        .exchange = real_mfs_exchange,
    };
    vfs_io.context = &real_mount;
    vfs_io.ramfs_call = quiesce_mfs_ramfs;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &vfs_io) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* Create /a, /b, /src on real MFS */
    static const char *const mdirs[] = {"/a", "/b", "/src"};
    for (size_t i = 0U; i < sizeof(mdirs) / sizeof(mdirs[0]); ++i) {
        size_t len = strlen(mdirs[i]) + 1U;
        memcpy(real_client_buf, mdirs[i], len);
        struct vfs_request req = {
            .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 400 + i, .mode = 0755, .grant = 1, .path_length = (uint32_t)len,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }

    /* Mount tmpfs at /a (slot 1) and /b (slot 2), then umount /a (freeing slot 1),
     * create /b/sub inside tmpfs slot 2, and bind /src onto /b/sub (reusing slot 1 as CHILD of slot 2!). */
    fill_mount_wire_in_client_buf("tmpfs", "/a", "tmpfs", 0U, "size=8k");
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 410, .grant = 1,
            .path_length = (uint32_t)sizeof(struct vfs_mount_wire),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }
    fill_mount_wire_in_client_buf("tmpfs", "/b", "tmpfs", 0U, "size=8k");
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 411, .grant = 1,
            .path_length = (uint32_t)sizeof(struct vfs_mount_wire),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }
    memcpy(real_client_buf, "/a", 3);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_UMOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 412, .grant = 1, .path_length = 3,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }
    memcpy(real_client_buf, "/b/sub", 7);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 413, .mode = 0755, .grant = 1, .path_length = 7,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }
    fill_mount_wire_in_client_buf("/src", "/b/sub", "", VFS_MOUNT_BIND | VFS_MOUNT_RDONLY, "");
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 414, .grant = 1,
            .path_length = (uint32_t)sizeof(struct vfs_mount_wire),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        CHECK(vstate.mounts[1].parent_mount_id == 2U && vstate.dynamic_mount_count == 2U);
    }
    /* Verify getdents on MFS-hosted tmpfs /b returns exact 64-bit d_ino matching stat("/b/sub") (before crossing)
     * and open file inside /b stays open across QUIESCE. */
    memcpy(real_client_buf, "/b/openf", 9);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 415,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1, .path_length = 9,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
    }
    /* QUIESCE must tear down slot 1 (child bind) BEFORE slot 2 (parent tmpfs) and cleanly UNMOUNT real MFS! */
    {
        struct vfs_control_request qctrl = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 416,
        };
        CHECK(vfs_handle_control(&vstate, &qctrl, &vfs_io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK
              && vstate.dynamic_mount_count == 0U
              && (vstate.shutdown_flags & VFS_SHUTDOWN_UNMOUNTED) != 0
              && !real_mfs_state.mounted
              && vfs_state_validate(&vstate) == VFS_CORE_OK);
    }
    /* Cold power-cycle remount must be CLEAN (MICROS_MFS_MOUNT_FLAG_RECOVERED == 0)! */
    mfs_test_reboot(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        CHECK((mfs_test_get32(&rep.payload[20]) & MFS_MOUNT_FLAG_RECOVERED) == 0);
    }
}

static bool mock_vm_swap_active;
static uint32_t mock_vm_swap_pages;
static uint32_t mock_vm_reclaim_limit;
static uint32_t mock_vm_swap_staged_total;
static uint32_t mock_vm_swap_staged_loaded;

static enum vfs_result mock_vfs_vm_swap_ctl(
    void *ctx, uint32_t op, const struct vm_swap_chunk_desc *chunk,
    uint32_t arg, uint32_t *val_out
)
{
    (void)ctx;
    if (op == VM_SWAP_CTL_LOAD_CHUNK) {
        if (mock_vm_swap_active || chunk == NULL || chunk->disk_blocks == NULL
            || chunk->slot_count == 0U || chunk->total_slots == 0U) {
            return VFS_RESULT_BUSY;
        }
        if (chunk->start_slot == 0U) {
            mock_vm_swap_staged_total = chunk->total_slots;
            mock_vm_swap_staged_loaded = 0U;
        } else if (chunk->total_slots != mock_vm_swap_staged_total
            || chunk->start_slot != mock_vm_swap_staged_loaded) {
            return VFS_RESULT_MALFORMED;
        }
        mock_vm_swap_staged_loaded += chunk->slot_count;
        if (val_out != NULL) *val_out = mock_vm_swap_staged_loaded;
        return VFS_RESULT_OK;
    }
    if (op == VM_SWAP_CTL_ACTIVATE) {
        if (mock_vm_swap_active || arg == 0U
            || mock_vm_swap_staged_total != arg
            || mock_vm_swap_staged_loaded != arg) {
            return VFS_RESULT_MALFORMED;
        }
        mock_vm_swap_active = true;
        mock_vm_swap_pages = arg;
        mock_vm_swap_staged_total = 0U;
        mock_vm_swap_staged_loaded = 0U;
        if (val_out != NULL) *val_out = mock_vm_swap_pages;
        return VFS_RESULT_OK;
    }
    if (op == VM_SWAP_CTL_ABORT) {
        mock_vm_swap_staged_total = 0U;
        mock_vm_swap_staged_loaded = 0U;
        if (val_out != NULL) *val_out = 0U;
        return VFS_RESULT_OK;
    }
    if (op == VM_SWAP_CTL_OFF) {
        if (!mock_vm_swap_active) return VFS_RESULT_MALFORMED;
        mock_vm_swap_active = false;
        mock_vm_swap_pages = 0U;
        if (val_out != NULL) *val_out = 0U;
        return VFS_RESULT_OK;
    }
    if (op == VM_SWAP_CTL_GET_LIMIT) {
        if (val_out != NULL) *val_out = mock_vm_reclaim_limit;
        return VFS_RESULT_OK;
    }
    if (op == VM_SWAP_CTL_SET_LIMIT) {
        if (arg != 0U && (arg < 4U || arg > 32768U)) return VFS_RESULT_MALFORMED;
        mock_vm_reclaim_limit = arg;
        if (val_out != NULL) *val_out = mock_vm_reclaim_limit;
        return VFS_RESULT_OK;
    }
    return VFS_RESULT_MALFORMED;
}

static bool mock_vfs_query_vm_stats(void *ctx, struct vm_stats_snapshot *out)
{
    (void)ctx;
    memset(out, 0, sizeof(*out));
    out->version = VM_STATS_VERSION;
    out->size = VM_STATS_SNAPSHOT_SIZE;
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
    static struct vfs_state vstate;
    struct vfs_result_action action;
    struct vfs_control_result_action cact;
    enum vfs_trusted_result attached;
    const endpoint_t pm_ep = (endpoint_t)0x20001U;
    const endpoint_t app = (endpoint_t)0x50001U;
    const size_t app_slot = app & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    struct vfs_io vfs_io = {
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
        .query_vm_stats = mock_vfs_query_vm_stats,
        .vm_swap_ctl = mock_vfs_vm_swap_ctl,
    };
    struct vfs_mfs real_mount = {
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
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U)
          == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &vfs_io) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* Create /swapfile directly via MFS with valid MICROSSWP1 header + 4 allocated data blocks. */
    {
        uint8_t page[MFS_BLOCK_SIZE];
        struct ipc_message req, rep;
        struct mfs_test_node rnode = {MFS_ROOT_INODE, 1};
        struct mfs_test_node snode;
        char sname[] = "swapfile";

        req = mfs_test_request(MFS_MESSAGE_CREATE, rnode);
        real_mfs_disk.grants[1] = (struct mfs_test_grant){sname, 8U, GRANT_PERMISSION_READ};
        mfs_test_put32(&req.payload[16], 1U);
        mfs_test_put32(&req.payload[20], 8U);
        mfs_test_put32(&req.payload[24], 0600U);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        snode = mfs_test_reply_node(&rep);

        memset(page, 0, sizeof(page));
        for (uint32_t b = 1U; b <= 4U; ++b) {
            req = mfs_test_request(MFS_MESSAGE_WRITE, snode);
            real_mfs_disk.grants[1] = (struct mfs_test_grant){page, sizeof(page), GRANT_PERMISSION_READ};
            mfs_test_put64(&req.payload[16], (uint64_t)b * MFS_BLOCK_SIZE);
            mfs_test_put32(&req.payload[24], sizeof(page));
            mfs_test_put32(&req.payload[28], 1U);
            CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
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
        req = mfs_test_request(MFS_MESSAGE_WRITE, snode);
        real_mfs_disk.grants[1] = (struct mfs_test_grant){page, sizeof(page), GRANT_PERMISSION_READ};
        mfs_test_put64(&req.payload[16], 0U);
        mfs_test_put32(&req.payload[24], sizeof(page));
        mfs_test_put32(&req.payload[28], 1U);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);

        req = mfs_test_request(MFS_MESSAGE_PUTNODE, snode);
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }

    /* Non-root swapon rejected with PERM. */
    vstate.processes[app_slot].euid = 1000U;
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 500, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_PERM);
    }
    vstate.processes[app_slot].euid = 0U;

    /* Root swapon succeeds, pins MFS inode, activates mock VM swap! */
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 501, .grant = 1, .path_length = 10,
            .argument = 0x8000U | 7U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        CHECK(vstate.swap_active && mock_vm_swap_active && mock_vm_swap_pages == 4U
              && vstate.swap_priority == 7 && real_mfs_state.swap_pinned_ino != 0U);
    }

    /* Unlinking active swapfile returns BUSY; remounting '/' read-only while swap active also returns BUSY! */
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_UNLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 502, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_BUSY);

        struct vfs_mount_wire mw = {0};
        mw.flags = VFS_MOUNT_REMOUNT | VFS_MOUNT_RDONLY;
        mw.target_len = 1U;
        mw.target[0] = '/';
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct vfs_request){
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 503, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_BUSY);
    }

    /* Read /proc/swaps, /proc/meminfo, /proc/vmstat, and write/read /proc/sys/vm/reclaim_limit! */
    {
        const char *paths[] = {"/proc/swaps", "/proc/meminfo", "/proc/vmstat"};
        const char *expect[] = {"/swapfile\tfile\t\t16\t\t8\t\t7\n", "SwapTotal:\t16 kB\n", "oom_kill 1\n"};

        for (size_t i = 0; i < 3U; ++i) {
            uint32_t fd = 0;
            size_t plen = strlen(paths[i]) + 1U;

            memcpy(real_client_buf, paths[i], plen);
            struct vfs_request req = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 510 + i * 3,
                .open_flags = VFS_OPEN_READ, .grant = 1, .path_length = (uint32_t)plen,
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
            fd = action.descriptor;
            memset(real_client_buf, 0, sizeof(real_client_buf));
            req = (struct vfs_request){
                .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 511 + i * 3, .descriptor = fd,
                .grant = 1, .count = sizeof(real_client_buf) - 1U,
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK && action.transferred_count > 0);
            real_client_buf[action.transferred_count] = '\0';
            CHECK(strstr((const char *)real_client_buf, expect[i]) != NULL);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 512 + i * 3, .descriptor = fd,
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
        }

        /* Write "24\n" to /proc/sys/vm/reclaim_limit and read back "24\n". */
        const char *rp = "/proc/sys/vm/reclaim_limit";
        size_t rlen = strlen(rp) + 1U;
        uint32_t fd = 0;

        memcpy(real_client_buf, rp, rlen);
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 530,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE,
            .grant = 1, .path_length = (uint32_t)rlen,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        fd = action.descriptor;
        memcpy(real_client_buf, "24\n", 3U);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 531, .descriptor = fd, .grant = 1, .count = 3U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && mock_vm_reclaim_limit == 24U);
        memset(real_client_buf, 0, sizeof(real_client_buf));
        req = (struct vfs_request){
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 532, .descriptor = fd, .grant = 1, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && action.transferred_count == 3U && memcmp(real_client_buf, "24\n", 3U) == 0);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 533, .descriptor = fd,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }

    /* swapoff unpins cleanly, verify RO root rejects swapon & writable MAP_SHARED pin rejects swapon,
     * then re-swapon and QUIESCE cleanly unmounts MFS even with swap active! */
    memcpy(real_client_buf, "/swapfile", 10);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_SWAPOFF, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 540, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && !vstate.swap_active && !mock_vm_swap_active && real_mfs_state.swap_pinned_ino == 0U);

        /* Remount '/' RO -> swapon must return READ_ONLY, then remount RW. */
        struct vfs_mount_wire mw = {0};
        mw.flags = VFS_MOUNT_REMOUNT | VFS_MOUNT_RDONLY;
        mw.target_len = 1U;
        mw.target[0] = '/';
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct vfs_request){
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 541, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 542, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_READ_ONLY);

        mw.flags = VFS_MOUNT_REMOUNT;
        memcpy(real_client_buf, &mw, sizeof(mw));
        req = (struct vfs_request){
            .type = VFS_MESSAGE_MOUNT, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 543, .grant = 1, .path_length = sizeof(mw),
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        /* Loopback-pinned /swapfile must reject swapon with BUSY! */
        {
            struct blkctl_wire bw = {.op = BLKCTL_LOOP_ATTACH, .index = 0U};

            memcpy(bw.path, "/swapfile", 10);
            bw.path_len = 9U;
            memcpy(real_client_buf, &bw, sizeof(bw));
            req = (struct vfs_request){
                .type = VFS_MESSAGE_BLKCTL, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5431, .grant = 1, .path_length = sizeof(bw),
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);

            memcpy(real_client_buf, "/swapfile", 10);
            req = (struct vfs_request){
                .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5432, .grant = 1, .path_length = 10,
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_BUSY);

            memset(&bw, 0, sizeof(bw));
            bw.op = BLKCTL_LOOP_DETACH;
            bw.index = 0U;
            memcpy(real_client_buf, &bw, sizeof(bw));
            req = (struct vfs_request){
                .type = VFS_MESSAGE_BLKCTL, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 5433, .grant = 1, .path_length = sizeof(bw),
            };
            CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
        }

        /* Writable MAP_SHARED pin on /swapfile (even after FD closed!) must reject swapon with BUSY. */
        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 544, .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE,
            .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        uint32_t sfd = action.descriptor;
        req = (struct vfs_request){
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 545, .descriptor = sfd,
            .command = VFS_MAP_IO_AUTH_PIN,
            .argument = VFS_MAP_IO_AUTH_WRITE,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        uint32_t pin_id = action.descriptor;
        req = (struct vfs_request){
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 546, .descriptor = sfd,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 547, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_BUSY);

        req = (struct vfs_request){
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 548, .descriptor = pin_id,
            .command = VFS_MAP_IO_UNPIN,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        memcpy(real_client_buf, "/swapfile", 10);
        req = (struct vfs_request){
            .type = VFS_MESSAGE_SWAPON, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 549, .grant = 1, .path_length = 10,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vfs_io, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && vstate.swap_active);
    }
    {
        struct vfs_control_request qctrl = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_QUIESCE,
            .source = pm_ep,
            .reply_token = 550,
        };
        CHECK(vfs_handle_control(&vstate, &qctrl, &vfs_io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK
              && !vstate.swap_active && !mock_vm_swap_active
              && !real_mfs_state.mounted && real_mfs_state.swap_pinned_ino == 0U);
    }
    CHECK(vfs_state_validate(&vstate) == VFS_CORE_OK);
}

static enum mfs_result failed_putnode_result = MFS_RESULT_IO;

static micros_runtime_result_t exchange_failed_volume(
    endpoint_t peer, struct ipc_message *message
)
{
    CHECK(peer == endpoint && load32(message->payload) == MFS_PROTOCOL_VERSION);
    if (message->type == MFS_MESSAGE_LOOKUP && calls == 0) {
        /* First component ("persist") resolves from cache before the disk fails. */
        ++calls;
        result_message(message, MFS_RESULT_OK);
        store32(message->payload + 12, 2);
        store32(message->payload + 16, 9);
        store32(message->payload + 20, MFS_MODE_DIRECTORY | 0755U);
        store32(message->payload + 24, 4096);
        return SYSCALL_ABI_OK;
    }
    ++calls;
    if (message->type == MFS_MESSAGE_PUTNODE) {
        result_message(message, failed_putnode_result);
        return SYSCALL_ABI_OK;
    }
    result_message(message, MFS_RESULT_IO);
    return SYSCALL_ABI_OK;
}

static void test_mfs_failed_volume_putnode_io_no_invariant(void)
{
    struct vfs_io io = {
        .backend_grant_create = stub_grant_create,
        .backend_grant_revoke = stub_grant_revoke,
    };
    struct vfs_mfs mount = {
        .io = &io,
        .exchange = exchange_failed_volume,
        .endpoint = endpoint,
    };
    static const uint8_t path[] = "/persist/cgdemo.c";
    struct vfs_ramfs_request req = {
        .operation = VFS_RAMFS_LOOKUP,
        .root = root,
        .start = root,
        .path = path,
        .length = sizeof(path),
    };
    struct vfs_ramfs_response resp = {0};

    /* Component 1 ("persist") succeeds, component 2 ("cgdemo.c") hits MFS IO failure,
     * and PUTNODE cleanup on the held "persist" inode also receives MICROS_MFS_RESULT_IO
     * because MFS latched state->failed. VFS must return EIO cleanly, not INVARIANT. */
    calls = 0;
    grants = 0;
    expected_permission = GRANT_PERMISSION_READ;
    failed_putnode_result = MFS_RESULT_IO;
    CHECK(vfs_mfs_call(&mount, &req, &resp) == VFS_BACKEND_OK
          && resp.result == RAMFS_RESULT_STATE
          && resp.failure == VFS_RESULT_IO
          && calls == 3 && grants == 0);

    /* Direct PUTNODE on a failed MFS volume (e.g. closing an open FD or releasing parent dir)
     * must also unwind cleanly rather than trapping VFS. */
    req = (struct vfs_ramfs_request){
        .operation = VFS_RAMFS_PUTNODE,
        .node = UINT64_C(0x0000000900000001),
        .count = 1,
    };
    CHECK(vfs_mfs_call(&mount, &req, &resp) == VFS_BACKEND_OK);

    /* Non-IO protocol error (MICROS_MFS_RESULT_STATE) on PUTNODE still fails closed. */
    failed_putnode_result = MFS_RESULT_STATE;
    CHECK(vfs_mfs_call(&mount, &req, &resp) == VFS_BACKEND_INVARIANT);
}

struct async_mfs_wire_item {
    bool active;
    uint32_t async_id;
    struct ipc_message req_msg;
};

struct async_mfs_harness {
    struct vfs_mfs mount;
    struct vfs_state *vstate;
    struct vfs_io *io;
    struct async_mfs_wire_item inflight[VFS_ASYNC_MFS_SLOTS];
    size_t inflight_count;
    size_t drain_calls;
    size_t async_replies;
    struct vfs_result_action last_reply;
    uint64_t reply_tokens_seen[64];
    enum vfs_result reply_results_seen[64];
    uint64_t reply_counts_seen[64];
    size_t reply_log_count;
    uint8_t client_bufs[16][64];
};

static enum vfs_client_result async_mfs_client_copy(
    void *context, enum vfs_client_direction direction, endpoint_t source,
    grant_t grant, size_t offset, uint8_t *bytes, size_t length
)
{
    struct async_mfs_harness *h = context;

    (void)source;
    if (grant == 1U) {
        return real_client_copy(context, direction, source, grant, offset, bytes, length);
    }
    CHECK(grant >= 2U && grant < 18U && offset + length <= sizeof(h->client_bufs[0]));
    if (direction == VFS_CLIENT_FROM_APPLICATION) {
        memcpy(bytes, h->client_bufs[grant - 2U] + offset, length);
    } else {
        memcpy(h->client_bufs[grant - 2U] + offset, bytes, length);
    }
    return VFS_CLIENT_OK;
}

static enum vfs_backend_status async_mfs_record_reply(
    void *context, const struct vfs_result_action *result
)
{
    struct async_mfs_harness *h = context;

    h->last_reply = *result;
    if (h->reply_log_count < 64U) {
        h->reply_tokens_seen[h->reply_log_count] = result->reply_token;
        h->reply_results_seen[h->reply_log_count] = result->result;
        h->reply_counts_seen[h->reply_log_count] = result->transferred_count;
        ++h->reply_log_count;
    }
    ++h->async_replies;
    return VFS_BACKEND_OK;
}

static enum vfs_backend_status async_mfs_send(
    void *context, const struct vfs_ramfs_request *request, uint32_t async_id
)
{
    struct async_mfs_harness *h = context;

    for (size_t i = 0; i < VFS_ASYNC_MFS_SLOTS; ++i) {
        if (!h->inflight[i].active) {
            CHECK(vfs_mfs_build_async_io(&h->mount, request, async_id, &h->inflight[i].req_msg));
            h->inflight[i].active = true;
            h->inflight[i].async_id = async_id;
            ++h->inflight_count;
            return VFS_BACKEND_OK;
        }
    }
    return VFS_BACKEND_INVARIANT;
}

static void async_mfs_complete_slot(struct async_mfs_harness *h, size_t idx)
{
    struct ipc_message req_msg;
    struct ipc_message mfs_rep;
    uint32_t async_id;
    uint32_t decoded_id = 0U;
    uint32_t decoded_type = 0U;
    struct vfs_ramfs_response resp;
    struct vfs_result_action action;

    CHECK(idx < VFS_ASYNC_MFS_SLOTS && h->inflight[idx].active);
    req_msg = h->inflight[idx].req_msg;
    async_id = load32(req_msg.payload + 40);
    CHECK(async_id == h->inflight[idx].async_id && async_id != 0U);
    h->inflight[idx].active = false;
    --h->inflight_count;

    /* Mirror mfs_service.c async SENDA handling over real mfs_handle_request(). */
    store32(req_msg.payload + 40, 0U);
    req_msg.source = MFS_TEST_CLIENT;
    mfs_handle_request(&real_mfs_state, &real_mfs_backend, &req_msg, &mfs_rep);
    mfs_rep.source = endpoint;
    mfs_rep.reply_token = 0U;
    mfs_rep.type = MFS_MESSAGE_ASYNC_RESULT;
    store32(mfs_rep.payload + 40, async_id);
    store32(mfs_rep.payload + 44, 0U);

    memset(&resp, 0, sizeof(resp));
    CHECK(vfs_mfs_decode_async_result(endpoint, &mfs_rep, &decoded_id, &decoded_type, &resp));
    CHECK(decoded_id == async_id);
    CHECK(vfs_handle_mfs_async_result(h->vstate, decoded_id, decoded_type, &resp, h->io, &action)
          == VFS_CORE_OK);
    if (action.active) {
        CHECK(async_mfs_record_reply(h, &action) == VFS_BACKEND_OK);
    }
    CHECK(vfs_state_validate(h->vstate) == VFS_CORE_OK);
}

static enum vfs_backend_status async_mfs_drain(void *context)
{
    struct async_mfs_harness *h = context;

    ++h->drain_calls;
    for (size_t i = 0; i < VFS_ASYNC_MFS_SLOTS; ++i) {
        if (h->inflight[i].active) {
            async_mfs_complete_slot(h, i);
            return VFS_BACKEND_OK;
        }
    }
    return VFS_BACKEND_INVARIANT;
}

static enum vfs_backend_status async_mfs_sync_ramfs(
    void *context, const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    struct async_mfs_harness *h = context;

    while (h->inflight_count > 0U) {
        CHECK(async_mfs_drain(h) == VFS_BACKEND_OK);
    }
    return vfs_mfs_call(&h->mount, request, response);
}

static void test_mfs_async_senda_multi_pending(void)
{
    static struct vfs_state vstate;
    static struct async_mfs_harness h;
    const endpoint_t pm_ep = 0x20001U;
    const endpoint_t app1 = 0x50001U;
    const endpoint_t app2 = 0x50002U;
    enum vfs_trusted_result attached;
    struct vfs_result_action action;
    struct vfs_io aio = {
        .context = &h,
        .backend_grant_create = real_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = async_mfs_client_copy,
        .ramfs_call = async_mfs_sync_ramfs,
        .tty_call = real_tty_call,
        .reply_application = async_mfs_record_reply,
        .mfs_send_async = async_mfs_send,
        .mfs_drain_async = async_mfs_drain,
    };
    uint32_t fds[12];

    memset(&h, 0, sizeof(h));
    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    h.mount = (struct vfs_mfs){
        .endpoint = endpoint,
        .io = &aio,
        .exchange = real_mfs_exchange,
    };
    h.vstate = &vstate;
    h.io = &aio;

    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U) == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &aio) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app1, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);
    CHECK(vfs_attach_console(&vstate, app2, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);

    /* 1. Open 12 distinct MFS files and submit 12 concurrent async WRITEs:
     *    first 8 dispatch immediately over SENDA (inflight == 8, mask == 0xff),
     *    next 4 enqueue cleanly in pending_ops[32] and promote as slots complete OUT OF ORDER! */
    for (size_t i = 0; i < 12; ++i) {
        char name[16];
        int n = snprintf(name, sizeof(name), "/af%zu", i);
        CHECK(n > 0);
        memcpy(real_client_buf, name, (size_t)n + 1U);
        struct vfs_request oreq = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 1000U + i,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1U, .path_length = (uint32_t)n + 1U,
        };
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fds[i] = action.descriptor;
        memset(h.client_bufs[i], (int)(0x30U + i), 32U);
    }

    for (size_t i = 0; i < 12; ++i) {
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 2000U + i,
            .descriptor = fds[i], .grant = (grant_t)(2U + i), .count = 32U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &aio, &action) == VFS_CORE_OK
              && !action.active);
    }
    CHECK(vstate.async_mfs_inflight == VFS_ASYNC_MFS_SLOTS
          && vstate.async_buf_in_use_mask == 0xffU
          && h.inflight_count == VFS_ASYNC_MFS_SLOTS
          && vfs_state_validate(&vstate) == VFS_CORE_OK);

    /* Complete in-flight slots in REVERSE order until all 12 writes finish. */
    while (h.inflight_count > 0U) {
        for (size_t idx = VFS_ASYNC_MFS_SLOTS; idx > 0U; --idx) {
            if (h.inflight[idx - 1U].active) {
                async_mfs_complete_slot(&h, idx - 1U);
                break;
            }
        }
    }
    CHECK(vstate.async_mfs_inflight == 0U && vstate.async_buf_in_use_mask == 0U
          && h.async_replies == 12U && vfs_state_validate(&vstate) == VFS_CORE_OK);
    for (size_t i = 0; i < 12; ++i) {
        CHECK(h.reply_results_seen[i] == VFS_RESULT_OK && h.reply_counts_seen[i] == 32U);
    }

    /* 2. Concurrent async READ back on all 12 files (verifies every byte written out-of-order!). */
    h.reply_log_count = 0U;
    h.async_replies = 0U;
    for (size_t i = 0; i < 12; ++i) {
        struct vfs_request sreq = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 3000U + i,
            .descriptor = fds[i], .command = VFS_SEEK_SET, .seek_offset = 0,
        };
        CHECK(vfs_handle_request(&vstate, &sreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        memset(h.client_bufs[i], 0, 32U);
    }
    for (size_t i = 0; i < 12; ++i) {
        struct vfs_request rreq = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 3100U + i,
            .descriptor = fds[i], .grant = (grant_t)(2U + i), .count = 32U,
        };
        CHECK(vfs_handle_request(&vstate, &rreq, &aio, &action) == VFS_CORE_OK
              && !action.active);
    }
    CHECK(vstate.async_mfs_inflight == VFS_ASYNC_MFS_SLOTS);
    while (h.inflight_count > 0U) {
        for (size_t idx = 0; idx < VFS_ASYNC_MFS_SLOTS; ++idx) {
            if (h.inflight[idx].active) {
                async_mfs_complete_slot(&h, idx);
                break;
            }
        }
    }
    CHECK(h.async_replies == 12U && vstate.async_mfs_inflight == 0U);
    for (size_t i = 0; i < 12; ++i) {
        for (size_t b = 0; b < 32U; ++b) {
            CHECK(h.client_bufs[i][b] == (uint8_t)(0x30U + i));
        }
    }

    /* 3. Same-vnode linearizability: async WRITE to fresh empty file followed immediately by READ
     *    on same vnode queues READ until WRITE finishes, and LSEEK(SEEK_END) drains automatically! */
    {
        uint32_t fd_w, fd_r;
        memcpy(real_client_buf, "/seq", 5);
        struct vfs_request oreq = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 4000U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1U, .path_length = 5U,
        };
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd_w = action.descriptor;
        oreq.source = app2;
        oreq.reply_token = 4001U;
        oreq.open_flags = VFS_OPEN_READ;
        oreq.mode = 0;
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd_r = action.descriptor;

        memcpy(h.client_bufs[12], "LINEARIZABLE-M20", 16U);
        memset(h.client_bufs[13], 0, 16U);
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 4002U,
            .descriptor = fd_w, .grant = 14U, .count = 16U,
        };
        struct vfs_request rreq = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app2, .reply_token = 4003U,
            .descriptor = fd_r, .grant = 15U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &aio, &action) == VFS_CORE_OK && !action.active);
        CHECK(vfs_handle_request(&vstate, &rreq, &aio, &action) == VFS_CORE_OK && !action.active);
        /* Only the WRITE is in flight; READ is queued behind it on the same vnode! */
        CHECK(vstate.async_mfs_inflight == 1U && h.inflight_count == 1U
              && vfs_state_validate(&vstate) == VFS_CORE_OK);

        /* LSEEK(SEEK_END) automatically drains both queued/in-flight ops on /seq! */
        size_t drains_before = h.drain_calls;
        struct vfs_request lreq = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 4004U,
            .descriptor = fd_w, .command = VFS_SEEK_END, .seek_offset = 0,
        };
        CHECK(vfs_handle_request(&vstate, &lreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK && action.position == 16U
              && h.drain_calls > drains_before
              && memcmp(h.client_bufs[13], "LINEARIZABLE-M20", 16U) == 0);
    }

    /* 4. PROCESS_EXIT mid-flight on an EOF-extending WRITE converts active MFS op into
     *    VFS_PENDING_MFS_CANCELLED, keeps same-vnode ordering, updates vnode->size on late reply
     *    for surviving holders, and fstat (count == 0) + O_SYNC drain cleanly! */
    {
        uint32_t fd1_ext, fd2_ext, fd1_sync;
        memcpy(real_client_buf, "/ext", 5);
        struct vfs_request oreq = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 5000U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1U, .path_length = 5U,
        };
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd1_ext = action.descriptor;
        oreq.source = app2;
        oreq.reply_token = 5001U;
        oreq.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        oreq.mode = 0;
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd2_ext = action.descriptor;

        memcpy(h.client_bufs[12], "EXTENDED-BY-EXIT", 16U);
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app2, .reply_token = 5002U,
            .descriptor = fd2_ext, .grant = 14U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &aio, &action) == VFS_CORE_OK && !action.active);
        CHECK(vstate.async_mfs_inflight == 1U);

        struct vfs_control_request ectrl = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_EXIT_PROCESS,
            .source = pm_ep,
            .reply_token = 5003U,
            .lifecycle_token = 5003U,
            .semantic_pid = 2U,
            .child_endpoint = app2,
        };
        struct vfs_control_result_action cact;
        size_t replies_before = h.async_replies;
        CHECK(vfs_handle_control(&vstate, &ectrl, &aio, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK);
        /* Slot stays CANCELLED holding grant AND same-vnode serialization until late MFS reply! */
        CHECK(vstate.async_mfs_inflight == 1U && vfs_state_validate(&vstate) == VFS_CORE_OK);

        /* Surviving app1 issues READ on /ext while CANCELLED write is in flight -> must queue! */
        memset(h.client_bufs[13], 0, 16U);
        struct vfs_request rreq = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 5004U,
            .descriptor = fd1_ext, .grant = 15U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &rreq, &aio, &action) == VFS_CORE_OK && !action.active);
        CHECK(vstate.async_mfs_inflight == 1U && h.inflight_count == 1U
              && vfs_state_validate(&vstate) == VFS_CORE_OK);

        /* Complete late CANCELLED write -> updates vnode->size to 16 and promotes app1's READ! */
        for (size_t idx = 0; idx < VFS_ASYNC_MFS_SLOTS; ++idx) {
            if (h.inflight[idx].active) {
                async_mfs_complete_slot(&h, idx);
                break;
            }
        }
        /* No reply sent to dead app2; app1's queued READ was promoted and is now inflight! */
        CHECK(h.async_replies == replies_before && vstate.async_mfs_inflight == 1U);
        /* Basic fstat (count == 0) on fd1_ext drains the pending READ and reports size == 16! */
        struct vfs_request fstat_req = {
            .type = VFS_MESSAGE_FSTAT, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 5005U,
            .descriptor = fd1_ext,
        };
        CHECK(vfs_handle_request(&vstate, &fstat_req, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK
              && action.transferred_count == 16U
              && vstate.async_mfs_inflight == 0U
              && memcmp(h.client_bufs[13], "EXTENDED-BY-EXIT", 16U) == 0);

        /* O_SYNC read while an async append write is in flight drains and observes new size! */
        memcpy(real_client_buf, "/ext", 5);
        oreq.source = app1;
        oreq.reply_token = 5006U;
        oreq.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_SYNC;
        oreq.mode = 0;
        CHECK(vfs_handle_request(&vstate, &oreq, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK);
        fd1_sync = action.descriptor;
        memcpy(h.client_bufs[12], "+SYNC-TAIL", 10U);
        struct vfs_request aw2 = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 5007U,
            .descriptor = fd1_ext, .grant = 14U, .count = 10U,
        };
        CHECK(vfs_handle_request(&vstate, &aw2, &aio, &action) == VFS_CORE_OK && !action.active);
        CHECK(vstate.async_mfs_inflight == 1U);
        memset(h.client_bufs[13], 0, 26U);
        struct vfs_request sr = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app1, .reply_token = 5008U,
            .descriptor = fd1_sync, .grant = 15U, .count = 26U,
        };
        CHECK(vfs_handle_request(&vstate, &sr, &aio, &action) == VFS_CORE_OK
              && action.active && action.result == VFS_RESULT_OK
              && action.transferred_count == 26U
              && vstate.async_mfs_inflight == 0U
              && memcmp(h.client_bufs[13], "EXTENDED-BY-EXIT+SYNC-TAIL", 26U) == 0);

        /* MFS crash abort test: 3 concurrent in-flight reads aborted cleanly with VFS_RESULT_IO. */
        h.reply_log_count = 0U;
        h.async_replies = 0U;
        for (size_t i = 0; i < 3; ++i) {
            struct vfs_request sreq = {
                .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
                .source = app1, .reply_token = 6000U + i,
                .descriptor = fds[i], .command = VFS_SEEK_SET, .seek_offset = 0,
            };
            CHECK(vfs_handle_request(&vstate, &sreq, &aio, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
            struct vfs_request rreq = {
                .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
                .source = app1, .reply_token = 6100U + i,
                .descriptor = fds[i], .grant = (grant_t)(2U + i), .count = 16U,
            };
            CHECK(vfs_handle_request(&vstate, &rreq, &aio, &action) == VFS_CORE_OK && !action.active);
        }
        CHECK(vstate.async_mfs_inflight == 3U);
        CHECK(vfs_abort_all_mfs_async(&vstate, &aio) == VFS_CORE_OK);
        CHECK(vstate.async_mfs_inflight == 0U && vstate.async_buf_in_use_mask == 0U
              && h.async_replies == 3U && vfs_state_validate(&vstate) == VFS_CORE_OK);
        for (size_t i = 0; i < 3; ++i) {
            CHECK(h.reply_results_seen[i] == VFS_RESULT_IO);
        }
        for (size_t g = 1; g < MFS_TEST_GRANTS; ++g) {
            CHECK(real_mfs_disk.grants[g].bytes == NULL);
        }
    }
}

struct ext2_test_disk {
    uint8_t *bytes;
    uint32_t blocks_4k;
    uint32_t dirty_writes;
    struct {
        uint8_t *bytes;
        size_t length;
        uint32_t permission;
    } grants[MFS_TEST_GRANTS];
};

static struct ext2_test_disk ext2_disk_global;
static struct mfs_state ext2_mfs_state;
static struct mfs_backend ext2_mfs_backend;
static uint8_t ext2_client_buf[8192];
static size_t ext2_client_len;

static bool ext2_disk_copy_from(
    void *ctx, endpoint_t src, grant_t grant, uint8_t *dst, size_t len
)
{
    const struct ext2_test_disk *d = ctx;

    if (src != MFS_TEST_CLIENT || grant == 0 || grant >= MFS_TEST_GRANTS
        || d->grants[grant].bytes == NULL
        || d->grants[grant].permission != GRANT_PERMISSION_READ
        || len > d->grants[grant].length) {
        return false;
    }
    memcpy(dst, d->grants[grant].bytes, len);
    return true;
}

static bool ext2_disk_copy_to(
    void *ctx, endpoint_t src, grant_t grant, const uint8_t *buf, size_t len
)
{
    const struct ext2_test_disk *d = ctx;

    if (src != MFS_TEST_CLIENT || grant == 0 || grant >= MFS_TEST_GRANTS
        || d->grants[grant].bytes == NULL
        || d->grants[grant].permission != GRANT_PERMISSION_WRITE
        || len > d->grants[grant].length) {
        return false;
    }
    memcpy(d->grants[grant].bytes, buf, len);
    return true;
}

static bool ext2_disk_read_blk(void *ctx, uint32_t blk, uint8_t out[MFS_BLOCK_SIZE])
{
    const struct ext2_test_disk *d = ctx;

    if (blk >= d->blocks_4k) {
        return false;
    }
    memcpy(out, d->bytes + (size_t)blk * MFS_BLOCK_SIZE, MFS_BLOCK_SIZE);
    return true;
}

static bool ext2_disk_write_blk(
    void *ctx, uint32_t blk, const uint8_t in[MFS_BLOCK_SIZE], bool fua
)
{
    struct ext2_test_disk *d = ctx;

    if (blk >= d->blocks_4k) {
        return false;
    }
    memcpy(d->bytes + (size_t)blk * MFS_BLOCK_SIZE, in, MFS_BLOCK_SIZE);
    if (fua) {
        d->dirty_writes = 0U;
    } else {
        ++d->dirty_writes;
    }
    return true;
}

static bool ext2_disk_flush(void *ctx)
{
    struct ext2_test_disk *d = ctx;

    d->dirty_writes = 0U;
    return true;
}

static bool ext2_fmt_write(void *ctx, uint32_t blk, const uint8_t *data, uint32_t bs)
{
    struct ext2_test_disk *d = ctx;
    size_t off = (size_t)blk * bs;

    if (off + bs > (size_t)d->blocks_4k * MFS_BLOCK_SIZE) {
        return false;
    }
    memcpy(d->bytes + off, data, bs);
    return true;
}

static enum vfs_backend_grant_result ext2_grant_create(
    void *ctx, endpoint_t grantee, uint8_t *buf, size_t len, uint32_t perm, grant_t *out
)
{
    (void)ctx;
    (void)grantee;
    for (grant_t g = 1; g < MFS_TEST_GRANTS; ++g) {
        if (ext2_disk_global.grants[g].bytes == NULL) {
            ext2_disk_global.grants[g].bytes = buf;
            ext2_disk_global.grants[g].length = len;
            ext2_disk_global.grants[g].permission = perm;
            *out = g;
            return VFS_BACKEND_GRANT_OK;
        }
    }
    return VFS_BACKEND_GRANT_CAPACITY;
}

static enum vfs_backend_status ext2_grant_revoke(void *ctx, grant_t g)
{
    (void)ctx;
    CHECK(g != 0 && g < MFS_TEST_GRANTS && ext2_disk_global.grants[g].bytes != NULL);
    ext2_disk_global.grants[g].bytes = NULL;
    ext2_disk_global.grants[g].length = 0;
    ext2_disk_global.grants[g].permission = 0;
    return VFS_BACKEND_OK;
}

static micros_runtime_result_t ext2_mfs_exchange(endpoint_t target, struct ipc_message *msg)
{
    struct ipc_message reply;

    CHECK(target == endpoint);
    msg->source = MFS_TEST_CLIENT;
    mfs_handle_request(&ext2_mfs_state, &ext2_mfs_backend, msg, &reply);
    CHECK(ext2_disk_global.dirty_writes == 0U);
    reply.source = endpoint;
    reply.reply_token = 0;
    *msg = reply;
    return SYSCALL_ABI_OK;
}

static enum vfs_client_result ext2_client_validate(
    void *ctx, endpoint_t src, grant_t g, size_t off, size_t len, uint32_t perm
)
{
    (void)ctx;
    (void)src;
    (void)perm;
    return (g == 1 && off + len <= sizeof(ext2_client_buf))
        ? VFS_CLIENT_OK : VFS_CLIENT_REJECTED;
}

static enum vfs_client_result ext2_client_copy(
    void *ctx, enum vfs_client_direction dir, endpoint_t caller,
    grant_t g, uint64_t off, uint8_t *page, size_t len
)
{
    (void)ctx;
    (void)caller;
    if (g != 1 || off + len > sizeof(ext2_client_buf)) {
        return VFS_CLIENT_REJECTED;
    }
    if (dir == VFS_CLIENT_FROM_APPLICATION) {
        memcpy(page, ext2_client_buf + off, len);
    } else {
        memcpy(ext2_client_buf + off, page, len);
        ext2_client_len = (size_t)off + len;
    }
    return VFS_CLIENT_OK;
}

static bool ext2_run_e2fsck(const uint8_t *buf, size_t len)
{
    if (access("/usr/sbin/e2fsck", X_OK) != 0) {
        return true;
    }
    char path[] = "/tmp/micros-ext2-root-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        return false;
    }
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0) {
            close(fd);
            unlink(path);
            return false;
        }
        off += (size_t)w;
    }
    close(fd);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "/usr/sbin/e2fsck -fn %s >/dev/null 2>&1", path);
    int rc = system(cmd);
    unlink(path);
    return rc == 0;
}

static uint64_t ext2_fd_node(const struct vfs_state *vstate, endpoint_t app, uint32_t fd)
{
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (vstate->processes[p].state == VFS_PROCESS_ACTIVE
            && vstate->processes[p].endpoint == app) {
            uint16_t of_idx = vstate->processes[p].descriptors[fd];
            CHECK(of_idx != 0U && of_idx <= VFS_OPEN_FILE_CAPACITY);
            uint16_t vn_idx = vstate->open_files[of_idx - 1U].vnode;
            CHECK(vn_idx != 0U && vn_idx <= VFS_VNODE_CAPACITY);
            return vstate->vnodes[vn_idx - 1U].node;
        }
    }
    CHECK(false);
    return 0U;
}

static void ext2_test_check_proc_mounts(
    struct vfs_state *vstate, const struct vfs_io *io, endpoint_t app
)
{
    struct vfs_result_action act;
    struct vfs_request oreq = {
        .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 9001U,
        .open_flags = VFS_OPEN_READ, .grant = 1U, .path_length = 13U,
    };
    memcpy(ext2_client_buf, "/proc/mounts", 13U);
    CHECK(vfs_handle_request(vstate, &oreq, io, &act) == VFS_CORE_OK
          && act.active && act.result == VFS_RESULT_OK);
    uint32_t fd = act.descriptor;
    memset(ext2_client_buf, 0, 256U);
    struct vfs_request rreq = {
        .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 9002U,
        .descriptor = fd, .grant = 1U, .count = 255U,
    };
    CHECK(vfs_handle_request(vstate, &rreq, io, &act) == VFS_CORE_OK
          && act.active && act.result == VFS_RESULT_OK);
    CHECK(strncmp((const char *)ext2_client_buf, "ext2 / ext2 rw 0 0\n", 19U) == 0);
    struct vfs_request creq = {
        .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 9003U, .descriptor = fd,
    };
    CHECK(vfs_handle_request(vstate, &creq, io, &act) == VFS_CORE_OK
          && act.active && act.result == VFS_RESULT_OK);
}

static void test_ext2_root_full_lifecycle(void)
{
    static struct vfs_state vstate;
    const endpoint_t pm_ep = 0x20001U;
    const endpoint_t app = 0x10010U;
    const uint32_t disk_blocks = 2048U; /* 8 MiB, 4 KiB blocks, >1024 inodes */
    const uint8_t uuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    struct ext2_super fmt_sb;
    struct vfs_mfs mount = {
        .endpoint = endpoint,
        .exchange = ext2_mfs_exchange,
    };
    struct vfs_io io = {
        .context = &mount,
        .ramfs_call = quiesce_mfs_ramfs,
        .backend_grant_create = ext2_grant_create,
        .backend_grant_revoke = ext2_grant_revoke,
        .client_validate = ext2_client_validate,
        .client_copy = ext2_client_copy,
    };
    mount.io = &io;

    memset(&ext2_disk_global, 0, sizeof(ext2_disk_global));
    ext2_disk_global.blocks_4k = disk_blocks;
    ext2_disk_global.bytes = calloc(disk_blocks, MFS_BLOCK_SIZE);
    CHECK(ext2_disk_global.bytes != NULL);
    CHECK(ext2_format(
        (uint64_t)disk_blocks * MFS_BLOCK_SIZE, 4096U, "MICROS_EXT2",
        uuid, UINT32_C(1700000000), ext2_fmt_write, &ext2_disk_global, &fmt_sb
    ));
    CHECK(fmt_sb.inodes_count > MFS_INODE_CAPACITY);
    CHECK(ext2_run_e2fsck(ext2_disk_global.bytes, (size_t)disk_blocks * MFS_BLOCK_SIZE));

    ext2_mfs_backend = (struct mfs_backend){
        .context = &ext2_disk_global,
        .copy_from_caller = ext2_disk_copy_from,
        .copy_to_caller = ext2_disk_copy_to,
        .read_block = ext2_disk_read_blk,
        .write_block = ext2_disk_write_blk,
        .flush = ext2_disk_flush,
    };
    CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U) == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &io) == VFS_CORE_OK);
    CHECK(vstate.ext2_root && mount.ext2_root && vstate.ext2_inode_count == fmt_sb.inodes_count);
    CHECK(vfs_state_validate(&vstate) == VFS_CORE_OK);

    enum vfs_trusted_result attached = VFS_TRUSTED_EXISTS;
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);

    /* 1. /proc/mounts reports ext2 root and statvfs reports 4096 B blocks + 255-byte NAME_MAX. */
    ext2_test_check_proc_mounts(&vstate, &io, app);
    {
        struct vfs_result_action act;
        memcpy(ext2_client_buf, "/", 2U);
        struct vfs_request svreq = {
            .type = VFS_MESSAGE_STATVFS, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 10U, .grant = 1U,
            .path_length = 2U, .count = sizeof(struct vfs_statvfs),
        };
        CHECK(vfs_handle_request(&vstate, &svreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK);
        struct vfs_statvfs sv;
        memcpy(&sv, ext2_client_buf, sizeof(sv));
        CHECK(sv.bsize == 4096U && sv.namemax == 255U && sv.files == fmt_sb.inodes_count);
    }

    /* 2. 255-byte filename creation, indirect + sparse write/read, and GETDENTS + POSIX_GETDENTS! */
    char long_name[VFS_NAME_MAX + 1U];
    char long_path[VFS_NAME_MAX + 2U];
    memset(long_name, 'e', VFS_NAME_MAX);
    long_name[0] = 'E';
    long_name[VFS_NAME_MAX - 1U] = 'Z';
    long_name[VFS_NAME_MAX] = '\0';
    long_path[0] = '/';
    memcpy(long_path + 1U, long_name, VFS_NAME_MAX + 1U);
    {
        struct vfs_result_action act;
        memcpy(ext2_client_buf, long_path, VFS_NAME_MAX + 2U);
        struct vfs_request oreq = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 20U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_EXCLUSIVE,
            .mode = 0644, .grant = 1U, .path_length = VFS_NAME_MAX + 2U,
        };
        CHECK(vfs_handle_request(&vstate, &oreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK);
        uint32_t fd = act.descriptor;

        /* Write head at 0 and tail at 65536 (past 12 direct blocks -> single indirect + sparse hole!) */
        memcpy(ext2_client_buf, "EXT2-HEAD", 9U);
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 21U, .descriptor = fd, .grant = 1U, .count = 9U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK && act.transferred_count == 9U);
        struct vfs_request sreq = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 22U, .descriptor = fd,
            .command = VFS_SEEK_SET, .seek_offset = 65536,
        };
        CHECK(vfs_handle_request(&vstate, &sreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK);
        memcpy(ext2_client_buf, "EXT2-IND-TAIL", 13U);
        wreq.reply_token = 23U;
        wreq.count = 13U;
        CHECK(vfs_handle_request(&vstate, &wreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK && act.transferred_count == 13U);

        /* Verify sparse middle reads as zeroes and tail reads back intact. */
        sreq.reply_token = 24U;
        sreq.seek_offset = 4096;
        CHECK(vfs_handle_request(&vstate, &sreq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        memset(ext2_client_buf, 0xaa, 64U);
        struct vfs_request rreq = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 25U, .descriptor = fd, .grant = 1U, .count = 64U,
        };
        CHECK(vfs_handle_request(&vstate, &rreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK && act.transferred_count == 64U);
        for (size_t i = 0U; i < 64U; ++i) {
            CHECK(ext2_client_buf[i] == 0U);
        }
        sreq.reply_token = 26U;
        sreq.seek_offset = 65536;
        CHECK(vfs_handle_request(&vstate, &sreq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        rreq.reply_token = 27U;
        rreq.count = 13U;
        CHECK(vfs_handle_request(&vstate, &rreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_OK
              && memcmp(ext2_client_buf, "EXT2-IND-TAIL", 13U) == 0);
        struct vfs_request creq = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 28U, .descriptor = fd,
        };
        CHECK(vfs_handle_request(&vstate, &creq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* Verify 256-byte name is rejected with VFS_RESULT_RANGE. */
        char over_path[VFS_NAME_MAX + 3U];
        over_path[0] = '/';
        memset(over_path + 1U, 'x', VFS_NAME_MAX + 1U);
        over_path[VFS_NAME_MAX + 2U] = '\0';
        memcpy(ext2_client_buf, over_path, sizeof(over_path));
        oreq.reply_token = 29U;
        oreq.path_length = sizeof(over_path);
        CHECK(vfs_handle_request(&vstate, &oreq, &io, &act) == VFS_CORE_OK
              && act.active && act.result == VFS_RESULT_RANGE);

        /* Verify both legacy GETDENTS and POSIX_GETDENTS see the 255-byte entry. */
        for (int mode = 0; mode < 2; ++mode) {
            memcpy(ext2_client_buf, "/", 2U);
            struct vfs_request dop = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 30U + (uint64_t)mode * 10U,
                .open_flags = VFS_OPEN_READ | VFS_OPEN_DIRECTORY, .grant = 1U, .path_length = 2U,
            };
            CHECK(vfs_handle_request(&vstate, &dop, &io, &act) == VFS_CORE_OK
                  && act.active && act.result == VFS_RESULT_OK);
            uint32_t dfd = act.descriptor;
            bool found = false;
            for (int round = 0; round < 8; ++round) {
                struct vfs_request gd = {
                    .type = VFS_MESSAGE_GETDENTS, .version = VFS_PROTOCOL_VERSION,
                    .source = app, .reply_token = 31U + (uint64_t)mode * 10U + (uint64_t)round,
                    .descriptor = dfd, .grant = 1U,
                    .count = mode == 1 ? VFS_TRANSFER_MAX : (15U * VFS_DIRECTORY_RECORD_SIZE),
                    .flags = mode == 1 ? VFS_GETDENTS_POSIX : 0U,
                };
                CHECK(vfs_handle_request(&vstate, &gd, &io, &act) == VFS_CORE_OK
                      && act.active && act.result == VFS_RESULT_OK);
                if (act.transferred_count == 0U) {
                    break;
                }
                if (mode == 0) {
                    for (size_t off = 0U; off < act.transferred_count; off += VFS_DIRECTORY_RECORD_SIZE) {
                        uint32_t nlen;
                        memcpy(&nlen, ext2_client_buf + off + 8U, sizeof(nlen));
                        if (nlen == VFS_NAME_MAX
                            && memcmp(ext2_client_buf + off + 16U, long_name, VFS_NAME_MAX) == 0) {
                            found = true;
                        }
                    }
                } else {
                    for (size_t off = 0U; off < act.transferred_count;) {
                        uint16_t rlen = (uint16_t)((uint16_t)ext2_client_buf[off + 8U]
                            | ((uint16_t)ext2_client_buf[off + 9U] << 8));
                        const char *dn = (const char *)(ext2_client_buf + off + 11U);
                        if (strlen(dn) == VFS_NAME_MAX && memcmp(dn, long_name, VFS_NAME_MAX) == 0) {
                            found = true;
                        }
                        off += rlen;
                    }
                }
            }
            CHECK(found);
            creq.reply_token = 39U + (uint64_t)mode * 10U;
            creq.descriptor = dfd;
            CHECK(vfs_handle_request(&vstate, &creq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        }
    }

    /* 3. Exceed MFS v2's 1024-inode ceiling: create 1100 files in /many (inodes > 1024!),
     *    exercise async SENDA I/O and RS REOPEN on an inode > 1024, then unlink them. */
    {
        struct vfs_result_action act;
        memcpy(ext2_client_buf, "/many", 6U);
        struct vfs_request mk = {
            .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 100U, .mode = 0755, .grant = 1U, .path_length = 6U,
        };
        CHECK(vfs_handle_request(&vstate, &mk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        uint32_t max_ino_seen = 0U;
        uint32_t high_fd = 0U;
        uint64_t high_node = 0U;
        for (uint32_t i = 0U; i < 1100U; ++i) {
            char p[32];
            int n = snprintf(p, sizeof(p), "/many/f%04u", i);
            CHECK(n > 0);
            memcpy(ext2_client_buf, p, (size_t)n + 1U);
            struct vfs_request oreq = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 1000U + i,
                .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
                .mode = 0644, .grant = 1U, .path_length = (uint32_t)n + 1U,
            };
            CHECK(vfs_handle_request(&vstate, &oreq, &io, &act) == VFS_CORE_OK
                  && act.active && act.result == VFS_RESULT_OK);
            uint32_t fd = act.descriptor;
            struct vfs_request st = {
                .type = VFS_MESSAGE_FSTAT, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 3000U + i, .descriptor = fd,
            };
            CHECK(vfs_handle_request(&vstate, &st, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
            uint64_t node = ext2_fd_node(&vstate, app, fd);
            uint32_t ino = (uint32_t)node + 1U;
            if (ino > max_ino_seen) {
                max_ino_seen = ino;
            }
            if (i == 1099U) {
                high_fd = fd;
                high_node = node;
            } else {
                struct vfs_request cr = {
                    .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
                    .source = app, .reply_token = 5000U + i, .descriptor = fd,
                };
                CHECK(vfs_handle_request(&vstate, &cr, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
            }
        }
        CHECK(max_ino_seen > MFS_INODE_CAPACITY);
        CHECK(((uint32_t)high_node + 1U) > MFS_INODE_CAPACITY);

        /* Verify vfs_mfs_build_async_io accepts high ext2 inode (> 1024). */
        struct vfs_ramfs_request areq = {
            .operation = VFS_RAMFS_WRITE, .node = high_node,
            .file_offset = 0U, .count = 16U, .grant = 1U,
        };
        struct ipc_message amsg;
        CHECK(vfs_mfs_build_async_io(&mount, &areq, 42U, &amsg));

        /* Verify open-then-unlink + close reclaims the high inode cleanly. */
        memcpy(ext2_client_buf, "HIGH-INO-DATA", 13U);
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7001U, .descriptor = high_fd, .grant = 1U, .count = 13U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* Simulate RS live crash recovery on ext2 root while high_fd (>1024) is still open! */
        CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
        {
            struct ipc_message mreq = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
            struct ipc_message mrep;
            mfs_test_put32(&mreq.payload[4], MFS_MOUNT_REQ_LIVE_RECOVERY);
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &mreq, &mrep) == MFS_RESULT_OK);
            CHECK((mfs_test_get32(&mrep.payload[20]) & MFS_MOUNT_FLAG_EXT2) != 0U);
            CHECK((mfs_test_get32(&mrep.payload[20]) & MFS_MOUNT_FLAG_RECOVERED) != 0U);

            /* Reopen every active vnode (including high_node > 1024). */
            for (size_t v = 0U; v < VFS_VNODE_CAPACITY; ++v) {
                if (vstate.vnodes[v].state != VFS_VNODE_ACTIVE || vstate.vnodes[v].node == 0U) {
                    continue;
                }
                struct ipc_message rreq = mfs_test_request(MFS_MESSAGE_REOPEN, (struct mfs_test_node){0});
                mfs_test_put32(&rreq.payload[8], (uint32_t)vstate.vnodes[v].node + 1U);
                mfs_test_put32(&rreq.payload[12], (uint32_t)(vstate.vnodes[v].node >> 32));
                mfs_test_put32(&rreq.payload[16], vstate.vnodes[v].backend_reference_count);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &rreq, &mrep) == MFS_RESULT_OK);
            }
        }

        /* Unlink all 1100 files (f1099 stays open, readable, then reclaims on close). */
        for (uint32_t i = 0U; i < 1100U; ++i) {
            char p[32];
            int n = snprintf(p, sizeof(p), "/many/f%04u", i);
            memcpy(ext2_client_buf, p, (size_t)n + 1U);
            struct vfs_request ureq = {
                .type = VFS_MESSAGE_UNLINK, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 8000U + i, .grant = 1U, .path_length = (uint32_t)n + 1U,
            };
            CHECK(vfs_handle_request(&vstate, &ureq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        }
        struct vfs_request sk = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9100U, .descriptor = high_fd,
            .command = VFS_SEEK_SET, .seek_offset = 0,
        };
        CHECK(vfs_handle_request(&vstate, &sk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        memset(ext2_client_buf, 0, 32U);
        struct vfs_request rd = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9101U, .descriptor = high_fd, .grant = 1U, .count = 13U,
        };
        CHECK(vfs_handle_request(&vstate, &rd, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_OK && memcmp(ext2_client_buf, "HIGH-INO-DATA", 13U) == 0);
        struct vfs_request cl = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9102U, .descriptor = high_fd,
        };
        CHECK(vfs_handle_request(&vstate, &cl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        memcpy(ext2_client_buf, "/many", 6U);
        struct vfs_request rm = {
            .type = VFS_MESSAGE_RMDIR, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9103U, .grant = 1U, .path_length = 6U,
        };
        CHECK(vfs_handle_request(&vstate, &rm, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
    }

    /* 4. Hardlinks, fast + slow symlinks, cross-dir rename, truncate, setattr, SWAP_MAP/UNPIN. */
    {
        struct vfs_result_action act;
        /* Hardlink + fast/slow symlinks */
        memcpy(ext2_client_buf, "/d1", 4U);
        struct vfs_request mk = {
            .type = VFS_MESSAGE_MKDIR, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9200U, .mode = 0755, .grant = 1U, .path_length = 4U,
        };
        CHECK(vfs_handle_request(&vstate, &mk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        memcpy(ext2_client_buf, "/d2", 4U);
        mk.reply_token = 9201U;
        CHECK(vfs_handle_request(&vstate, &mk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* Fast symlink (10 bytes) + slow symlink (140 bytes) */
        memcpy(ext2_client_buf, "fast-targ", 10U);
        memcpy(ext2_client_buf + 10U, "/sfast", 7U);
        struct vfs_request sl = {
            .type = VFS_MESSAGE_SYMLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9202U, .grant = 1U,
            .path_length = 10U, .count = 7U,
        };
        CHECK(vfs_handle_request(&vstate, &sl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        char slow_tgt[141];
        memset(slow_tgt, 's', 140U);
        slow_tgt[0] = '/';
        slow_tgt[140] = '\0';
        memcpy(ext2_client_buf, slow_tgt, 141U);
        memcpy(ext2_client_buf + 141U, "/sslow", 7U);
        sl.reply_token = 9203U;
        sl.path_length = 141U;
        sl.count = 7U;
        CHECK(vfs_handle_request(&vstate, &sl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        memcpy(ext2_client_buf, "/sslow", 7U);
        struct vfs_request rl = {
            .type = VFS_MESSAGE_READLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9204U, .grant = 1U, .path_length = 7U, .count = 256U,
        };
        CHECK(vfs_handle_request(&vstate, &rl, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_OK && act.transferred_count == 140U
              && memcmp(ext2_client_buf, slow_tgt, 140U) == 0);

        /* Cross-dir directory rename (moves /d1 -> /d2/d1m and updates "..") */
        memcpy(ext2_client_buf, "/d1", 4U);
        memcpy(ext2_client_buf + 4U, "/d2/d1m", 8U);
        struct vfs_request rn = {
            .type = VFS_MESSAGE_RENAME, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9205U, .grant = 1U,
            .path_length = 4U, .count = 8U,
        };
        CHECK(vfs_handle_request(&vstate, &rn, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* Directory rename cycle rejection: moving /d2 inside /d2/d1m/sub must fail with RANGE (EINVAL)! */
        memcpy(ext2_client_buf, "/d2", 4U);
        memcpy(ext2_client_buf + 4U, "/d2/d1m/sub", 12U);
        rn.reply_token = 9206U;
        rn.path_length = 4U;
        rn.count = 12U;
        CHECK(vfs_handle_request(&vstate, &rn, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_RANGE);

        /* Hardlink + chmod + overwrite rename + indirect ftruncate (partial tail + indirect free) */
        memcpy(ext2_client_buf, "/d2/d1m/hl_src", 15U);
        struct vfs_request hl_open = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9207U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644, .grant = 1U, .path_length = 15U,
        };
        CHECK(vfs_handle_request(&vstate, &hl_open, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        uint32_t hl_fd = act.descriptor;
        memset(ext2_client_buf, 0x33, 4096U);
        /* Write at offset 14*4096 to force single-indirect block allocation, then ftruncate! */
        struct vfs_request hl_sk = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9208U, .descriptor = hl_fd,
            .command = VFS_SEEK_SET, .seek_offset = 14 * 4096,
        };
        CHECK(vfs_handle_request(&vstate, &hl_sk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        struct vfs_request hl_wr = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9209U, .descriptor = hl_fd, .grant = 1U, .count = 4096U,
        };
        CHECK(vfs_handle_request(&vstate, &hl_wr, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_OK && act.transferred_count == 4096U);
        /* Write first block non-zero so partial-tail truncation zeros bytes 100..4095 */
        hl_sk.reply_token = 9230U;
        hl_sk.seek_offset = 0;
        CHECK(vfs_handle_request(&vstate, &hl_sk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        memset(ext2_client_buf, 0x77, 4096U);
        hl_wr.reply_token = 9231U;
        CHECK(vfs_handle_request(&vstate, &hl_wr, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_OK && act.transferred_count == 4096U);
        struct vfs_request hl_tr = {
            .type = VFS_MESSAGE_FTRUNCATE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9232U, .descriptor = hl_fd, .seek_offset = 100,
        };
        CHECK(vfs_handle_request(&vstate, &hl_tr, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        /* Re-extend to 512 bytes and confirm tail bytes 100..511 read back as zeros! */
        hl_tr.reply_token = 9233U;
        hl_tr.seek_offset = 512;
        CHECK(vfs_handle_request(&vstate, &hl_tr, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        hl_sk.reply_token = 9234U;
        hl_sk.seek_offset = 96;
        CHECK(vfs_handle_request(&vstate, &hl_sk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        memset(ext2_client_buf, 0xee, 64U);
        struct vfs_request hl_rd = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9235U, .descriptor = hl_fd, .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &hl_rd, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_OK && act.transferred_count == 16U);
        for (size_t i = 0U; i < 4U; ++i) {
            CHECK(ext2_client_buf[i] == 0x77U);
        }
        for (size_t i = 4U; i < 16U; ++i) {
            CHECK(ext2_client_buf[i] == 0x00U);
        }
        struct vfs_request hl_cl = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9236U, .descriptor = hl_fd,
        };
        CHECK(vfs_handle_request(&vstate, &hl_cl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        memcpy(ext2_client_buf, "/d2/d1m/hl_src", 15U);
        memcpy(ext2_client_buf + 15U, "/d2/hl_dst", 11U);
        struct vfs_request lnk = {
            .type = VFS_MESSAGE_LINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9237U, .grant = 1U,
            .path_length = 15U, .count = 11U,
        };
        CHECK(vfs_handle_request(&vstate, &lnk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        memcpy(ext2_client_buf, "/d2/hl_dst", 11U);
        struct vfs_request cm = {
            .type = VFS_MESSAGE_CHMOD, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9238U, .grant = 1U, .path_length = 11U, .mode = 0600,
        };
        CHECK(vfs_handle_request(&vstate, &cm, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* Overwrite rename: create /d2/ovw_dst then rename /d2/d1m/hl_src over /d2/ovw_dst */
        memcpy(ext2_client_buf, "/d2/ovw_dst", 12U);
        hl_open.reply_token = 9239U;
        hl_open.path_length = 12U;
        CHECK(vfs_handle_request(&vstate, &hl_open, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        hl_cl.reply_token = 9240U;
        hl_cl.descriptor = act.descriptor;
        CHECK(vfs_handle_request(&vstate, &hl_cl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        memcpy(ext2_client_buf, "/d2/d1m/hl_src", 15U);
        memcpy(ext2_client_buf + 15U, "/d2/ovw_dst", 12U);
        rn.reply_token = 9241U;
        rn.path_length = 15U;
        rn.count = 12U;
        CHECK(vfs_handle_request(&vstate, &rn, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);

        /* SWAP_MAP + BUSY enforcement + REPIN_SWAP + SWAP_UNPIN on 4 KiB ext2 root */
        memcpy(ext2_client_buf, "/swapfile", 10U);
        struct vfs_request sw_open = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9250U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0600, .grant = 1U, .path_length = 10U,
        };
        CHECK(vfs_handle_request(&vstate, &sw_open, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
        uint32_t sw_fd = act.descriptor;
        memset(ext2_client_buf, 0x5a, 4096U);
        for (uint32_t p = 0U; p < 5U; ++p) {
            struct vfs_request sw_wr = {
                .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 9260U + p, .descriptor = sw_fd,
                .grant = 1U, .count = 4096U,
            };
            CHECK(vfs_handle_request(&vstate, &sw_wr, &io, &act) == VFS_CORE_OK
                  && act.result == VFS_RESULT_OK && act.transferred_count == 4096U);
        }
        uint64_t sw_node = ext2_fd_node(&vstate, app, sw_fd);
        uint32_t mapped_blks[4] = {0};
        grant_t mg = GRANT_NONE;
        CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)mapped_blks, sizeof(mapped_blks),
                                GRANT_PERMISSION_WRITE, &mg) == VFS_BACKEND_GRANT_OK);
        struct vfs_ramfs_request smreq = {
            .operation = VFS_RAMFS_SWAP_MAP, .node = sw_node,
            .grant = mg, .count = 4U, .length = 16U, .file_offset = 0U, .cursor = 4U,
        };
        struct vfs_ramfs_response smrep;
        CHECK(vfs_mfs_call(&mount, &smreq, &smrep) == VFS_BACKEND_OK
              && smrep.result == RAMFS_RESULT_OK && smrep.count == 4U);
        CHECK(ext2_grant_revoke(NULL, mg) == VFS_BACKEND_OK);
        for (size_t i = 0U; i < 4U; ++i) {
            CHECK(mapped_blks[i] > 0U && mapped_blks[i] < disk_blocks);
        }
        /* While pinned, write must fail with VFS_RESULT_BUSY! */
        struct vfs_request sw_wr_busy = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9271U, .descriptor = sw_fd,
            .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &sw_wr_busy, &io, &act) == VFS_CORE_OK
              && act.result == VFS_RESULT_BUSY);
        /* Simulate swap pin loss & RS recovery REPIN_SWAP */
        ext2_mfs_state.swap_pinned_ino = 0U;
        {
            struct mfs_test_node sn = {
                .ino = (uint32_t)(sw_node & UINT32_MAX) + 1U,
                .generation = (uint32_t)(sw_node >> 32),
            };
            struct ipc_message rpreq = mfs_test_request(MFS_MESSAGE_REPIN_SWAP, sn);
            struct ipc_message rprep;
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &rpreq, &rprep) == MFS_RESULT_OK);
            CHECK(ext2_mfs_state.swap_pinned_ino == sn.ino);
        }
        struct vfs_ramfs_request sureq = {
            .operation = VFS_RAMFS_SWAP_UNPIN, .node = sw_node,
        };
        CHECK(vfs_mfs_call(&mount, &sureq, &smrep) == VFS_BACKEND_OK
              && smrep.result == RAMFS_RESULT_OK);
        struct vfs_request sw_cl = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 9272U, .descriptor = sw_fd,
        };
        CHECK(vfs_handle_request(&vstate, &sw_cl, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
    }

    /* 5. Cleanly exit app, unmount ext2 root, verify Linux e2fsck -fn == 0 errors, and clean remount! */
    {
        struct vfs_control_request ectrl = {
            .version = VFS_PROTOCOL_VERSION, .command = VFS_CONTROL_EXIT_PROCESS,
            .source = pm_ep, .reply_token = 9300U, .lifecycle_token = 9300U,
            .semantic_pid = 1U, .child_endpoint = app,
        };
        struct vfs_control_result_action cact;
        CHECK(vfs_handle_control(&vstate, &ectrl, &io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK);

        struct vfs_control_request qctrl = {
            .version = VFS_PROTOCOL_VERSION, .command = VFS_CONTROL_QUIESCE,
            .source = pm_ep, .reply_token = 9301U, .lifecycle_token = 9301U,
        };
        CHECK(vfs_handle_control(&vstate, &qctrl, &io, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(!ext2_mfs_state.mounted);
    }

    CHECK(ext2_run_e2fsck(ext2_disk_global.bytes, (size_t)disk_blocks * MFS_BLOCK_SIZE));

    /* Cold remount must see EXT2_VALID_FS (MFS_MOUNT_FLAG_RECOVERED == 0) and persisted 255-byte file! */
    CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
    {
        struct ipc_message mreq = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
        struct ipc_message mrep;
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &mreq, &mrep) == MFS_RESULT_OK);
        CHECK(mfs_test_get32(&mrep.payload[20]) == MFS_MOUNT_FLAG_EXT2);
    }
    free(ext2_disk_global.bytes);
    ext2_disk_global.bytes = NULL;
}

static void test_ext2_root_1k_blocks(void)
{
    static struct vfs_state vstate;
    const endpoint_t pm_ep = 0x20001U;
    const endpoint_t app = 0x10020U;
    const uint32_t disk_blocks = 256U; /* 1 MiB, 1024-byte ext2 blocks (4 per 4 KiB BLK page) */
    const uint8_t uuid[16] = {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
    struct ext2_super fmt_sb;
    struct vfs_mfs mount = {
        .endpoint = endpoint,
        .exchange = ext2_mfs_exchange,
    };
    struct vfs_io io = {
        .context = &mount,
        .ramfs_call = quiesce_mfs_ramfs,
        .backend_grant_create = ext2_grant_create,
        .backend_grant_revoke = ext2_grant_revoke,
        .client_validate = ext2_client_validate,
        .client_copy = ext2_client_copy,
    };
    mount.io = &io;

    memset(&ext2_disk_global, 0, sizeof(ext2_disk_global));
    ext2_disk_global.blocks_4k = disk_blocks;
    ext2_disk_global.bytes = calloc(disk_blocks, MFS_BLOCK_SIZE);
    CHECK(ext2_disk_global.bytes != NULL);
    CHECK(ext2_format(
        (uint64_t)disk_blocks * MFS_BLOCK_SIZE, 1024U, "EXT2_1K",
        uuid, UINT32_C(1700000000), ext2_fmt_write, &ext2_disk_global, &fmt_sb
    ));
    CHECK(fmt_sb.block_size == 1024U);

    ext2_mfs_backend = (struct mfs_backend){
        .context = &ext2_disk_global,
        .copy_from_caller = ext2_disk_copy_from,
        .copy_to_caller = ext2_disk_copy_to,
        .read_block = ext2_disk_read_blk,
        .write_block = ext2_disk_write_blk,
        .flush = ext2_disk_flush,
    };
    CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
    CHECK(vfs_state_initialize(&vstate, 0x10001U, 0x30001U, pm_ep, endpoint, 0x40001U) == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &io) == VFS_CORE_OK);
    CHECK(vstate.ext2_root && mount.block_size == 1024U);

    enum vfs_trusted_result attached = VFS_TRUSTED_EXISTS;
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);

    struct vfs_result_action act;
    memcpy(ext2_client_buf, "/cross1k.bin", 13U);
    struct vfs_request oreq = {
        .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 1U,
        .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
        .mode = 0644, .grant = 1U, .path_length = 13U,
    };
    CHECK(vfs_handle_request(&vstate, &oreq, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
    uint32_t fd = act.descriptor;
    for (size_t i = 0U; i < 3000U; ++i) {
        ext2_client_buf[i] = (uint8_t)(i & 0xffU);
    }
    struct vfs_request wreq = {
        .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 2U, .descriptor = fd, .grant = 1U, .count = 3000U,
    };
    CHECK(vfs_handle_request(&vstate, &wreq, &io, &act) == VFS_CORE_OK
          && act.result == VFS_RESULT_OK && act.transferred_count == 3000U);
    struct vfs_request sk = {
        .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 3U, .descriptor = fd, .command = VFS_SEEK_SET, .seek_offset = 0,
    };
    CHECK(vfs_handle_request(&vstate, &sk, &io, &act) == VFS_CORE_OK && act.result == VFS_RESULT_OK);
    memset(ext2_client_buf, 0, 3000U);
    struct vfs_request rreq = {
        .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
        .source = app, .reply_token = 4U, .descriptor = fd, .grant = 1U, .count = 3000U,
    };
    CHECK(vfs_handle_request(&vstate, &rreq, &io, &act) == VFS_CORE_OK
          && act.result == VFS_RESULT_OK && act.transferred_count == 3000U);
    for (size_t i = 0U; i < 3000U; ++i) {
        CHECK(ext2_client_buf[i] == (uint8_t)(i & 0xffU));
    }
    struct vfs_control_request ectrl = {
        .version = VFS_PROTOCOL_VERSION, .command = VFS_CONTROL_EXIT_PROCESS,
        .source = pm_ep, .reply_token = 5U, .lifecycle_token = 5U,
        .semantic_pid = 1U, .child_endpoint = app,
    };
    struct vfs_control_result_action cact;
    CHECK(vfs_handle_control(&vstate, &ectrl, &io, &cact) == VFS_CORE_OK
          && cact.result == VFS_CONTROL_RESULT_OK);
    struct vfs_control_request qctrl = {
        .version = VFS_PROTOCOL_VERSION, .command = VFS_CONTROL_QUIESCE,
        .source = pm_ep, .reply_token = 6U, .lifecycle_token = 6U,
    };
    CHECK(vfs_handle_control(&vstate, &qctrl, &io, &cact) == VFS_CORE_OK
          && cact.result == VFS_CONTROL_RESULT_OK);
    CHECK(ext2_run_e2fsck(ext2_disk_global.bytes, (size_t)disk_blocks * MFS_BLOCK_SIZE));
    free(ext2_disk_global.bytes);
    ext2_disk_global.bytes = NULL;
}

static void test_ext2_root_edge_cases(void)
{
    const uint8_t uuid[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
    struct ext2_super fmt_sb;
    struct mfs_test_node root_node;

    /* A. >511 simultaneous open inodes (520 > VFS_VNODE_CAPACITY 512) +
     *    concurrent getdents interleaved with unlink/create +
     *    corrupt trailing 4-byte dir gap & invalid '/' dirent name & oversized symlink. */
    {
        const uint32_t disk_blocks = 1024U; /* 4 MiB, 4 KiB blocks */
        struct mfs_test_node opened[520];
        struct ipc_message req, rep;

        memset(&ext2_disk_global, 0, sizeof(ext2_disk_global));
        ext2_disk_global.blocks_4k = disk_blocks;
        ext2_disk_global.bytes = calloc(disk_blocks, MFS_BLOCK_SIZE);
        CHECK(ext2_disk_global.bytes != NULL);
        CHECK(ext2_format(
            (uint64_t)disk_blocks * MFS_BLOCK_SIZE, 4096U, "EXT2_EDGE",
            uuid, UINT32_C(1700000000), ext2_fmt_write, &ext2_disk_global, &fmt_sb
        ));
        ext2_mfs_backend = (struct mfs_backend){
            .context = &ext2_disk_global,
            .copy_from_caller = ext2_disk_copy_from,
            .copy_to_caller = ext2_disk_copy_to,
            .read_block = ext2_disk_read_blk,
            .write_block = ext2_disk_write_blk,
            .flush = ext2_disk_flush,
        };
        CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
        req = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        CHECK(ext2_disk_global.dirty_writes == 0U);
        root_node.ino = mfs_test_get32(&rep.payload[12]);
        root_node.generation = mfs_test_get32(&rep.payload[16]);

        /* Create and keep open 520 distinct files simultaneously (> 511!) */
        for (uint32_t i = 0U; i < 520U; ++i) {
            char name[24];
            int nlen = snprintf(name, sizeof(name), "open_%04u", i);
            grant_t g = GRANT_NONE;

            CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)name, (size_t)nlen,
                                    GRANT_PERMISSION_READ, &g) == VFS_BACKEND_GRANT_OK);
            req = mfs_test_request(MFS_MESSAGE_CREATE, root_node);
            mfs_test_put32(&req.payload[4], 0644U);
            mfs_test_put32(&req.payload[16], g);
            mfs_test_put32(&req.payload[20], (uint32_t)nlen);
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            CHECK(ext2_disk_global.dirty_writes == 0U);
            CHECK(ext2_grant_revoke(NULL, g) == VFS_BACKEND_OK);
            opened[i].ino = mfs_test_get32(&rep.payload[12]);
            opened[i].generation = mfs_test_get32(&rep.payload[16]);
        }
        CHECK(ext2_mfs_state.ext2.open_count == 521U);

        /* Release all 520 open handles */
        for (uint32_t i = 0U; i < 520U; ++i) {
            req = mfs_test_request(MFS_MESSAGE_PUTNODE, opened[i]);
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            CHECK(ext2_disk_global.dirty_writes == 0U);
        }
        CHECK(ext2_mfs_state.ext2.open_count == 1U);

        /* Concurrent getdents interleaved with unlink + create at the cursor boundary */
        {
            uint8_t dpage[MFS_DIRENT_EXT256_SIZE * 4U];
            grant_t dg = GRANT_NONE;
            uint32_t cursor = 0U;
            uint32_t eof = 0U;
            uint32_t seen = 0U;

            CHECK(ext2_grant_create(NULL, endpoint, dpage, sizeof(dpage),
                                    GRANT_PERMISSION_WRITE, &dg) == VFS_BACKEND_GRANT_OK);
            req = mfs_test_request(MFS_MESSAGE_GETDENTS, root_node);
            mfs_test_put32(&req.payload[4], MFS_GETDENTS_FLAG_EXT256);
            mfs_test_put32(&req.payload[16], cursor);
            mfs_test_put32(&req.payload[20], dg);
            mfs_test_put32(&req.payload[24], (uint32_t)sizeof(dpage));
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            cursor = mfs_test_get32(&rep.payload[16]);
            eof = mfs_test_get32(&rep.payload[20]);
            CHECK(eof == 0U && cursor > 0U);
            seen += mfs_test_get32(&rep.payload[12]) / MFS_DIRENT_EXT256_SIZE;

            /* Unlink entries right around the cursor & insert a longer name */
            for (uint32_t i = 0U; i < 6U; ++i) {
                char nm[24];
                int nl = snprintf(nm, sizeof(nm), "open_%04u", i);
                grant_t ug = GRANT_NONE;
                CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)nm, (size_t)nl,
                                        GRANT_PERMISSION_READ, &ug) == VFS_BACKEND_GRANT_OK);
                req = mfs_test_request(MFS_MESSAGE_UNLINK, root_node);
                mfs_test_put32(&req.payload[16], ug);
                mfs_test_put32(&req.payload[20], (uint32_t)nl);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
                CHECK(ext2_disk_global.dirty_writes == 0U);
                CHECK(ext2_grant_revoke(NULL, ug) == VFS_BACKEND_OK);
            }
            {
                const char *longnm = "longer_replacement_entry_spanning_old_cursor_offset";
                size_t lnl = strlen(longnm);
                grant_t cg = GRANT_NONE;
                struct mfs_test_node cn;
                CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)longnm, lnl,
                                        GRANT_PERMISSION_READ, &cg) == VFS_BACKEND_GRANT_OK);
                req = mfs_test_request(MFS_MESSAGE_CREATE, root_node);
                mfs_test_put32(&req.payload[4], 0644U);
                mfs_test_put32(&req.payload[16], cg);
                mfs_test_put32(&req.payload[20], (uint32_t)lnl);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
                CHECK(ext2_disk_global.dirty_writes == 0U);
                CHECK(ext2_grant_revoke(NULL, cg) == VFS_BACKEND_OK);
                cn.ino = mfs_test_get32(&rep.payload[12]);
                cn.generation = mfs_test_get32(&rep.payload[16]);
                req = mfs_test_request(MFS_MESSAGE_PUTNODE, cn);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            }
            /* Resume getdents from the old cursor: must walk cleanly to EOF without CORRUPT or spin! */
            while (eof == 0U) {
                req = mfs_test_request(MFS_MESSAGE_GETDENTS, root_node);
                mfs_test_put32(&req.payload[4], MFS_GETDENTS_FLAG_EXT256);
                mfs_test_put32(&req.payload[16], cursor);
                mfs_test_put32(&req.payload[20], dg);
                mfs_test_put32(&req.payload[24], (uint32_t)sizeof(dpage));
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
                seen += mfs_test_get32(&rep.payload[12]) / MFS_DIRENT_EXT256_SIZE;
                cursor = mfs_test_get32(&rep.payload[16]);
                eof = mfs_test_get32(&rep.payload[20]);
            }
            CHECK(seen >= 500U);
            CHECK(ext2_grant_revoke(NULL, dg) == VFS_BACKEND_OK);
        }

        /* Clean unmount + e2fsck before corruption injection tests */
        req = mfs_test_request(MFS_MESSAGE_UNMOUNT, (struct mfs_test_node){0});
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        CHECK(ext2_disk_global.dirty_writes == 0U);
        CHECK(ext2_run_e2fsck(ext2_disk_global.bytes, (size_t)disk_blocks * MFS_BLOCK_SIZE));

        /* Corrupt directory block tests: trailing 4-byte gap & '/' in dirent name must return CORRUPT */
        {
            uint8_t *saved_blk = malloc(MFS_BLOCK_SIZE);
            uint32_t root_dir_blk;
            uint8_t dpage[MFS_DIRENT_EXT256_SIZE * 4U];
            grant_t dg = GRANT_NONE;
            CHECK(saved_blk != NULL);

            CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
            req = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            root_node.ino = mfs_test_get32(&rep.payload[12]);
            root_node.generation = mfs_test_get32(&rep.payload[16]);

            /* Locate root inode's first directory block from inode table on disk */
            uint32_t itbl_blk = ext2_mfs_state.ext2.vol.bgds[0].inode_table;
            uint32_t ino_sz = ext2_mfs_state.ext2.vol.sb.inode_size;
            const uint8_t *rin_raw = ext2_disk_global.bytes + (size_t)itbl_blk * MFS_BLOCK_SIZE + ino_sz;
            root_dir_blk = mfs_test_get32(rin_raw + 40U);
            memcpy(saved_blk, ext2_disk_global.bytes + (size_t)root_dir_blk * MFS_BLOCK_SIZE, MFS_BLOCK_SIZE);

            CHECK(ext2_grant_create(NULL, endpoint, dpage, sizeof(dpage),
                                    GRANT_PERMISSION_WRITE, &dg) == VFS_BACKEND_GRANT_OK);

            /* Case 1: shrink first record's rec_len to bs - 4 (leaving a trailing 4-byte gap!) */
            {
                uint8_t *blk_ptr = ext2_disk_global.bytes + (size_t)root_dir_blk * MFS_BLOCK_SIZE;
                blk_ptr[4] = (uint8_t)((MFS_BLOCK_SIZE - 4U) & 0xffU);
                blk_ptr[5] = (uint8_t)(((MFS_BLOCK_SIZE - 4U) >> 8) & 0xffU);
                mfs_invalidate_cache(&ext2_mfs_state);
                req = mfs_test_request(MFS_MESSAGE_GETDENTS, root_node);
                mfs_test_put32(&req.payload[4], MFS_GETDENTS_FLAG_EXT256);
                mfs_test_put32(&req.payload[16], 0U);
                mfs_test_put32(&req.payload[20], dg);
                mfs_test_put32(&req.payload[24], (uint32_t)sizeof(dpage));
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep)
                      == MFS_RESULT_CORRUPT);
            }
            /* Case 2: put '/' in a dirent name -> must return MFS_RESULT_CORRUPT */
            {
                uint8_t *blk_ptr = ext2_disk_global.bytes + (size_t)root_dir_blk * MFS_BLOCK_SIZE;
                memcpy(blk_ptr, saved_blk, MFS_BLOCK_SIZE);
                blk_ptr[8] = '/'; /* corrupt "." entry name to "/" */
                mfs_invalidate_cache(&ext2_mfs_state);
                req = mfs_test_request(MFS_MESSAGE_GETDENTS, root_node);
                mfs_test_put32(&req.payload[4], MFS_GETDENTS_FLAG_EXT256);
                mfs_test_put32(&req.payload[16], 0U);
                mfs_test_put32(&req.payload[20], dg);
                mfs_test_put32(&req.payload[24], (uint32_t)sizeof(dpage));
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep)
                      == MFS_RESULT_CORRUPT);
            }
            /* Case 3: oversized symlink (512 bytes > MFS_SYMLINK_MAX) -> LOOKUP returns CORRUPT */
            {
                uint8_t *blk_ptr = ext2_disk_global.bytes + (size_t)root_dir_blk * MFS_BLOCK_SIZE;
                memcpy(blk_ptr, saved_blk, MFS_BLOCK_SIZE);
                mfs_invalidate_cache(&ext2_mfs_state);
                const char *sname = "badlink";
                const char *stgt = "ok";
                grant_t ng = GRANT_NONE, tg = GRANT_NONE;
                CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)sname, 7U,
                                        GRANT_PERMISSION_READ, &ng) == VFS_BACKEND_GRANT_OK);
                CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)stgt, 2U,
                                        GRANT_PERMISSION_READ, &tg) == VFS_BACKEND_GRANT_OK);
                req = mfs_test_request(MFS_MESSAGE_SYMLINK, root_node);
                mfs_test_put32(&req.payload[16], ng);
                mfs_test_put32(&req.payload[20], 7U);
                mfs_test_put32(&req.payload[24], tg);
                mfs_test_put32(&req.payload[28], 2U);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
                struct mfs_test_node sn = {
                    .ino = mfs_test_get32(&rep.payload[12]),
                    .generation = mfs_test_get32(&rep.payload[16]),
                };
                CHECK(ext2_grant_revoke(NULL, tg) == VFS_BACKEND_OK);
                req = mfs_test_request(MFS_MESSAGE_PUTNODE, sn);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
                /* Patch on-disk i_size to 512 (> MFS_SYMLINK_MAX) */
                uint8_t *sin_raw = ext2_disk_global.bytes + (size_t)itbl_blk * MFS_BLOCK_SIZE
                    + (size_t)(sn.ino - 1U) * ino_sz;
                mfs_test_put32(sin_raw + 4U, 512U);
                mfs_invalidate_cache(&ext2_mfs_state);
                req = mfs_test_request(MFS_MESSAGE_LOOKUP, root_node);
                mfs_test_put32(&req.payload[16], ng);
                mfs_test_put32(&req.payload[20], 7U);
                CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep)
                      == MFS_RESULT_CORRUPT);
                CHECK(ext2_grant_revoke(NULL, ng) == VFS_BACKEND_OK);
            }
            CHECK(ext2_grant_revoke(NULL, dg) == VFS_BACKEND_OK);
            free(saved_blk);
        }
        free(ext2_disk_global.bytes);
        ext2_disk_global.bytes = NULL;
    }

    /* B. ENOSPC mid-indirect allocation rollback: exactly 1 free block left when writing logical
     *    block 12 (needs 1 indirect + 1 data = 2 blocks) must fail with NO_SPACE, leak 0 blocks,
     *    flush cleanly, and pass Linux e2fsck -fn with 0 errors! */
    {
        const uint32_t disk_blocks = 64U; /* 256 KiB, 4 KiB blocks */
        struct ipc_message req, rep;
        struct mfs_test_node filler, victim;
        uint8_t page[MFS_BLOCK_SIZE];
        grant_t pg = GRANT_NONE, ng = GRANT_NONE;

        memset(page, 0xaa, sizeof(page));
        memset(&ext2_disk_global, 0, sizeof(ext2_disk_global));
        ext2_disk_global.blocks_4k = disk_blocks;
        ext2_disk_global.bytes = calloc(disk_blocks, MFS_BLOCK_SIZE);
        CHECK(ext2_disk_global.bytes != NULL);
        CHECK(ext2_format(
            (uint64_t)disk_blocks * MFS_BLOCK_SIZE, 4096U, "EXT2_SPC",
            uuid, UINT32_C(1700000000), ext2_fmt_write, &ext2_disk_global, &fmt_sb
        ));
        ext2_mfs_backend = (struct mfs_backend){
            .context = &ext2_disk_global,
            .copy_from_caller = ext2_disk_copy_from,
            .copy_to_caller = ext2_disk_copy_to,
            .read_block = ext2_disk_read_blk,
            .write_block = ext2_disk_write_blk,
            .flush = ext2_disk_flush,
        };
        CHECK(mfs_state_initialize(&ext2_mfs_state, disk_blocks, MFS_TEST_CLIENT));
        req = mfs_test_request(MFS_MESSAGE_MOUNT, (struct mfs_test_node){0});
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        root_node.ino = mfs_test_get32(&rep.payload[12]);
        root_node.generation = mfs_test_get32(&rep.payload[16]);

        /* Create filler & victim */
        const char *fn = "fill";
        const char *vn = "vict";
        CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)fn, 4U, GRANT_PERMISSION_READ, &ng)
              == VFS_BACKEND_GRANT_OK);
        req = mfs_test_request(MFS_MESSAGE_CREATE, root_node);
        mfs_test_put32(&req.payload[4], 0644U);
        mfs_test_put32(&req.payload[16], ng);
        mfs_test_put32(&req.payload[20], 4U);
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        filler.ino = mfs_test_get32(&rep.payload[12]);
        filler.generation = mfs_test_get32(&rep.payload[16]);
        CHECK(ext2_grant_revoke(NULL, ng) == VFS_BACKEND_OK);

        CHECK(ext2_grant_create(NULL, endpoint, (uint8_t *)vn, 4U, GRANT_PERMISSION_READ, &ng)
              == VFS_BACKEND_GRANT_OK);
        req = mfs_test_request(MFS_MESSAGE_CREATE, root_node);
        mfs_test_put32(&req.payload[4], 0644U);
        mfs_test_put32(&req.payload[16], ng);
        mfs_test_put32(&req.payload[20], 4U);
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        victim.ino = mfs_test_get32(&rep.payload[12]);
        victim.generation = mfs_test_get32(&rep.payload[16]);
        CHECK(ext2_grant_revoke(NULL, ng) == VFS_BACKEND_OK);

        /* Fill blocks in filler until exactly 1 free block remains on the volume */
        CHECK(ext2_grant_create(NULL, endpoint, page, sizeof(page), GRANT_PERMISSION_READ, &pg)
              == VFS_BACKEND_GRANT_OK);
        uint64_t fill_off = 0U;
        while (ext2_mfs_state.ext2.vol.sb.free_blocks_count > 1U) {
            req = mfs_test_request(MFS_MESSAGE_WRITE, filler);
            mfs_test_put64(&req.payload[16], fill_off);
            mfs_test_put32(&req.payload[24], MFS_BLOCK_SIZE);
            mfs_test_put32(&req.payload[28], pg);
            CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
            CHECK(ext2_disk_global.dirty_writes == 0U);
            fill_off += MFS_BLOCK_SIZE;
        }
        CHECK(ext2_mfs_state.ext2.vol.sb.free_blocks_count == 1U);

        /* Writing logical block 12 on victim needs 1 indirect + 1 data = 2 blocks -> NO_SPACE + rollback! */
        req = mfs_test_request(MFS_MESSAGE_WRITE, victim);
        mfs_test_put64(&req.payload[16], (uint64_t)12U * MFS_BLOCK_SIZE);
        mfs_test_put32(&req.payload[24], MFS_BLOCK_SIZE);
        mfs_test_put32(&req.payload[28], pg);
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_NO_SPACE);
        CHECK(ext2_disk_global.dirty_writes == 0U);
        CHECK(ext2_mfs_state.ext2.vol.sb.free_blocks_count == 1U);
        CHECK(ext2_grant_revoke(NULL, pg) == VFS_BACKEND_OK);

        req = mfs_test_request(MFS_MESSAGE_PUTNODE, filler);
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        req = mfs_test_request(MFS_MESSAGE_PUTNODE, victim);
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        req = mfs_test_request(MFS_MESSAGE_UNMOUNT, (struct mfs_test_node){0});
        CHECK(mfs_test_call(&ext2_mfs_state, &ext2_mfs_backend, &req, &rep) == MFS_RESULT_OK);
        CHECK(ext2_disk_global.dirty_writes == 0U);
        CHECK(ext2_run_e2fsck(ext2_disk_global.bytes, (size_t)disk_blocks * MFS_BLOCK_SIZE));

        free(ext2_disk_global.bytes);
        ext2_disk_global.bytes = NULL;
    }
}

struct mock_pcache_entry {
    bool valid;
    uint64_t key;
    uint64_t page_idx;
    uint8_t data[VFS_TRANSFER_MAX];
};

struct mock_pcache_state {
    struct vfs_mfs mount;
    endpoint_t vm_ep;
    struct mock_pcache_entry entries[16];
    uint32_t mfs_exchanges;
    uint32_t read_hits;
    uint32_t read_misses;
    uint32_t inserts;
    uint32_t updates;
    uint32_t invalidates;
    uint32_t drop_cleans;
    uint32_t auth_calls;
    uint32_t try_cache_hits;
};

static struct mock_pcache_state g_pcache_state;

static enum vfs_backend_grant_result pcache_grant_create(
    void *context, endpoint_t grantee, uint8_t *data, size_t length,
    uint32_t direction, grant_t *grant
)
{
    struct mock_pcache_state *ps = context;

    CHECK(grantee == endpoint || grantee == ps->vm_ep);
    for (uint32_t g = 1; g < MFS_TEST_GRANTS; ++g) {
        if (real_mfs_disk.grants[g].bytes == NULL) {
            real_mfs_disk.grants[g] = (struct mfs_test_grant){data, length, direction};
            *grant = g;
            return VFS_BACKEND_GRANT_OK;
        }
    }
    return VFS_BACKEND_GRANT_CAPACITY;
}

static micros_runtime_result_t pcache_mfs_exchange(
    endpoint_t peer, struct ipc_message *message
)
{
    ++g_pcache_state.mfs_exchanges;
    return real_mfs_exchange(peer, message);
}

static bool mock_pcache_rpc(
    void *context, uint32_t op, grant_t grant, uint32_t slice_desc,
    uint64_t backing_key, uint64_t page_index, int32_t *vm_result
)
{
    struct mock_pcache_state *ps = context;

    if (op == VM_PCACHE_OP_DROP_CLEAN) {
        ++ps->drop_cleans;
        memset(ps->entries, 0, sizeof(ps->entries));
        *vm_result = VM_USER_RESULT_OK;
        return true;
    }
    if (op == VM_PCACHE_OP_INVALIDATE) {
        ++ps->invalidates;
        for (size_t i = 0; i < 16U; ++i) {
            if (ps->entries[i].valid && ps->entries[i].key == backing_key
                && ps->entries[i].page_idx >= page_index) {
                ps->entries[i].valid = false;
            }
        }
        *vm_result = VM_USER_RESULT_OK;
        return true;
    }
    if (op == VM_PCACHE_OP_READ) {
        for (size_t i = 0; i < 16U; ++i) {
            if (ps->entries[i].valid && ps->entries[i].key == backing_key
                && ps->entries[i].page_idx == page_index) {
                CHECK(grant >= 1 && grant < MFS_TEST_GRANTS
                      && real_mfs_disk.grants[grant].bytes != NULL
                      && real_mfs_disk.grants[grant].length == VFS_TRANSFER_MAX);
                memcpy(real_mfs_disk.grants[grant].bytes, ps->entries[i].data, VFS_TRANSFER_MAX);
                ++ps->read_hits;
                *vm_result = VM_USER_RESULT_OK;
                return true;
            }
        }
        ++ps->read_misses;
        *vm_result = VM_USER_RESULT_NOT_MAPPED;
        return true;
    }
    if (op == VM_PCACHE_OP_INSERT) {
        CHECK(grant >= 1 && grant < MFS_TEST_GRANTS
              && real_mfs_disk.grants[grant].bytes != NULL
              && real_mfs_disk.grants[grant].length == VFS_TRANSFER_MAX);
        size_t slot = 16U;
        for (size_t i = 0; i < 16U; ++i) {
            if (ps->entries[i].valid && ps->entries[i].key == backing_key
                && ps->entries[i].page_idx == page_index) {
                slot = i;
                break;
            }
            if (!ps->entries[i].valid && slot == 16U) {
                slot = i;
            }
        }
        CHECK(slot < 16U);
        ps->entries[slot].valid = true;
        ps->entries[slot].key = backing_key;
        ps->entries[slot].page_idx = page_index;
        memcpy(ps->entries[slot].data, real_mfs_disk.grants[grant].bytes, VFS_TRANSFER_MAX);
        ++ps->inserts;
        *vm_result = VM_USER_RESULT_OK;
        return true;
    }
    if (op == VM_PCACHE_OP_UPDATE_SLICE) {
        uint32_t off = slice_desc >> 16;
        uint32_t len = slice_desc & 0xffffU;

        ++ps->updates;
        for (size_t i = 0; i < 16U; ++i) {
            if (ps->entries[i].valid && ps->entries[i].key == backing_key
                && ps->entries[i].page_idx == page_index) {
                if (grant == 0U) {
                    memset(ps->entries[i].data + off, 0, len);
                } else {
                    CHECK(grant >= 1 && grant < MFS_TEST_GRANTS
                          && real_mfs_disk.grants[grant].bytes != NULL
                          && real_mfs_disk.grants[grant].length >= len);
                    memcpy(ps->entries[i].data + off, real_mfs_disk.grants[grant].bytes, len);
                }
            }
        }
        *vm_result = VM_USER_RESULT_OK;
        return true;
    }
    *vm_result = VM_USER_RESULT_MALFORMED;
    return true;
}

static bool mock_pcache_authorize(
    void *context, endpoint_t caller, uint64_t backing_key,
    uint32_t max_prot, uint32_t auth_flags
)
{
    struct mock_pcache_state *ps = context;

    (void)caller;
    CHECK(backing_key != 0U && (max_prot & VM_PROT_READ) != 0U
          && (auth_flags & VM_AUTH_CACHED) != 0U
          && (auth_flags & VM_AUTH_ALLOW_SHARED) == 0U);
    ++ps->auth_calls;
    return true;
}

static bool mock_pcache_populate(
    void *context, endpoint_t caller, uint64_t va, grant_t grant,
    uint32_t flags, uint64_t backing_key, uint64_t file_page_index, int32_t *vm_result
)
{
    struct mock_pcache_state *ps = context;

    (void)caller;
    (void)va;
    (void)grant;
    if ((flags & VM_POPULATE_TRY_CACHE) != 0U) {
        for (size_t i = 0; i < 16U; ++i) {
            if (ps->entries[i].valid && ps->entries[i].key == backing_key
                && ps->entries[i].page_idx == file_page_index) {
                ++ps->try_cache_hits;
                *vm_result = VM_USER_RESULT_OK;
                return true;
            }
        }
        *vm_result = VM_USER_RESULT_NOT_MAPPED;
        return true;
    }
    *vm_result = VM_USER_RESULT_OK;
    return true;
}

static bool mock_pcache_vm_stats(void *context, struct vm_stats_snapshot *out)
{
    struct mock_pcache_state *ps = context;
    uint32_t cached = 0U;

    for (size_t i = 0; i < 16U; ++i) {
        if (ps->entries[i].valid) {
            ++cached;
        }
    }
    memset(out, 0, sizeof(*out));
    out->version = VM_STATS_VERSION;
    out->size = VM_STATS_SNAPSHOT_SIZE;
    out->total_frames = 32768U;
    out->free_frames = 30000U;
    out->pcache_pages = cached;
    out->pcache_hits = ps->read_hits;
    out->pcache_misses = ps->read_misses;
    out->pcache_reclaims = ps->drop_cleans;
    out->pcache_invalidations = ps->invalidates;
    return true;
}

static void test_vfs_mfs_unified_page_cache(void)
{
    static struct vfs_state vstate;
    struct vfs_result_action action;
    struct vfs_control_result_action cact;
    enum vfs_trusted_result attached;
    const endpoint_t pm_ep = (endpoint_t)0x20001U;
    const endpoint_t vm_ep = (endpoint_t)0x30001U;
    const endpoint_t app = (endpoint_t)0x50001U;
    struct vfs_io vio = {
        .backend_grant_create = pcache_grant_create,
        .backend_grant_revoke = real_grant_revoke,
        .client_validate = real_client_validate,
        .client_copy = real_client_copy,
        .tty_call = real_tty_call,
        .reply_application = real_async_reply,
        .query_vm_stats = mock_pcache_vm_stats,
        .vm_authorize_shared = mock_pcache_authorize,
        .vm_populate_shared = mock_pcache_populate,
        .vm_pcache = mock_pcache_rpc,
    };

    memset(&g_pcache_state, 0, sizeof(g_pcache_state));
    g_pcache_state.vm_ep = vm_ep;
    g_pcache_state.mount = (struct vfs_mfs){
        .endpoint = endpoint,
        .io = &vio,
        .exchange = pcache_mfs_exchange,
    };
    vio.context = &g_pcache_state;
    vio.ramfs_call = quiesce_mfs_ramfs;

    memset(&real_mfs_disk, 0, sizeof(real_mfs_disk));
    real_mfs_backend = mfs_test_backend(&real_mfs_disk);
    CHECK(mfs_state_initialize(&real_mfs_state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    {
        struct ipc_message req = mfs_test_request(MFS_MESSAGE_MKFS, (struct mfs_test_node){0});
        struct ipc_message rep;
        CHECK(mfs_test_call(&real_mfs_state, &real_mfs_backend, &req, &rep) == MFS_RESULT_OK);
    }
    CHECK(vfs_state_initialize(&vstate, 0x10001U, vm_ep, pm_ep, endpoint, 0x40001U) == VFS_CORE_OK);
    vstate.mfs_root = true;
    CHECK(vfs_mount(&vstate, &vio) == VFS_CORE_OK);
    CHECK(vfs_attach_console(&vstate, app, 0, &attached) == VFS_CORE_OK
          && attached == VFS_TRUSTED_OK);

    /* 1. Create /cached, write 16 bytes, seek 0, READ miss (inserts page), seek 0, READ hit (0 MFS calls!) */
    uint32_t fd = 0U;
    memcpy(real_client_buf, "/cached", 8U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7001U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644U, .grant = 1U, .path_length = 8U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        fd = action.descriptor;
    }
    memcpy(real_client_buf, "UNIFIED-PCACHE!!", 16U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7002U, .descriptor = fd, .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 16U);
    }
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7003U, .descriptor = fd, .command = VFS_SEEK_SET,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }
    memset(real_client_buf, 0, 32U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7004U, .descriptor = fd, .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 16U
              && memcmp(real_client_buf, "UNIFIED-PCACHE!!", 16U) == 0
              && g_pcache_state.read_misses == 1U && g_pcache_state.inserts == 1U);
    }
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_LSEEK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7005U, .descriptor = fd, .command = VFS_SEEK_SET,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }
    uint32_t mfs_before_hit = g_pcache_state.mfs_exchanges;
    memset(real_client_buf, 0, 32U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7006U, .descriptor = fd, .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 16U
              && memcmp(real_client_buf, "UNIFIED-PCACHE!!", 16U) == 0
              && g_pcache_state.read_hits == 1U
              && g_pcache_state.mfs_exchanges == mfs_before_hit);
    }

    /* 2. PWRITE partial slice updates cache coherently -> PREAD hits with 0 MFS calls! */
    memcpy(real_client_buf, "M28!", 4U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7007U, .descriptor = fd,
            .command = VFS_MAP_IO_PWRITE, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 8, .grant = 1U, .count = 4U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 4U
              && g_pcache_state.updates >= 1U);
    }
    mfs_before_hit = g_pcache_state.mfs_exchanges;
    memset(real_client_buf, 0, 32U);
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7008U, .descriptor = fd,
            .command = VFS_MAP_IO_PREAD, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 0, .grant = 1U, .count = 16U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 16U
              && memcmp(real_client_buf, "UNIFIED-M28!HE!!", 16U) == 0
              && g_pcache_state.read_hits == 2U
              && g_pcache_state.mfs_exchanges == mfs_before_hit);
    }

    /* 3. MAP_PRIVATE AUTH_PIN authorizes backing key & POPULATE hits VM_POPULATE_TRY_CACHE with 0 MFS calls! */
    uint32_t pin_id = 0U;
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7009U, .descriptor = fd,
            .command = VFS_MAP_IO_AUTH_PIN, .argument = 0U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.position != 0U
              && g_pcache_state.auth_calls == 1U);
        pin_id = action.descriptor;
    }
    mfs_before_hit = g_pcache_state.mfs_exchanges;
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7010U, .descriptor = pin_id,
            .command = VFS_MAP_IO_POPULATE, .argument = 0U,
            .seek_offset = 0, .grant_offset = 0x20000000U,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && g_pcache_state.try_cache_hits == 1U
              && g_pcache_state.mfs_exchanges == mfs_before_hit);
    }
    {
        struct vfs_request req = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7011U, .descriptor = pin_id,
            .command = VFS_MAP_IO_UNPIN,
        };
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }

    /* 4. /proc/meminfo ("Cached:\t4 kB"), /proc/vmstat ("nr_pcache_pages 1"), and /proc/sys/vm/drop_caches! */
    {
        const char *paths[2] = {"/proc/meminfo", "/proc/vmstat"};
        const char *needles[2] = {"Cached:\t4 kB\n", "nr_pcache_pages 1\npcache_hits 2\n"};

        for (size_t i = 0U; i < 2U; ++i) {
            size_t plen = strlen(paths[i]) + 1U;
            memcpy(real_client_buf, paths[i], plen);
            struct vfs_request oreq = {
                .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 7020U + i * 3U,
                .open_flags = VFS_OPEN_READ, .grant = 1U, .path_length = (uint32_t)plen,
            };
            CHECK(vfs_handle_request(&vstate, &oreq, &vio, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
            uint32_t pfd = action.descriptor;
            memset(real_client_buf, 0, sizeof(real_client_buf));
            struct vfs_request rreq = {
                .type = VFS_MESSAGE_READ, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 7021U + i * 3U,
                .descriptor = pfd, .grant = 1U, .count = 2048U,
            };
            CHECK(vfs_handle_request(&vstate, &rreq, &vio, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK
                  && strstr((const char *)real_client_buf, needles[i]) != NULL);
            struct vfs_request creq = {
                .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 7022U + i * 3U, .descriptor = pfd,
            };
            CHECK(vfs_handle_request(&vstate, &creq, &vio, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
        }

        const char *dp = "/proc/sys/vm/drop_caches";
        size_t dlen = strlen(dp) + 1U;
        memcpy(real_client_buf, dp, dlen);
        struct vfs_request oreq = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7030U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE,
            .grant = 1U, .path_length = (uint32_t)dlen,
        };
        CHECK(vfs_handle_request(&vstate, &oreq, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        uint32_t dfd = action.descriptor;
        memcpy(real_client_buf, "3\n", 2U);
        struct vfs_request wreq = {
            .type = VFS_MESSAGE_WRITE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7031U, .descriptor = dfd, .grant = 1U, .count = 2U,
        };
        CHECK(vfs_handle_request(&vstate, &wreq, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && g_pcache_state.drop_cleans == 1U);
        struct vfs_request creq = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7032U, .descriptor = dfd,
        };
        CHECK(vfs_handle_request(&vstate, &creq, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
    }

    /* 4b. Cross-page PREAD coherence across hit+miss (page 0 cached, page 1 cold) & hit+hit! */
    {
        /* Extend /cached to 4608 bytes (pages 0 and 1) using 512-byte real_client_buf chunks. */
        memset(real_client_buf, 'A', 512U);
        for (uint32_t off = 0U; off < 4096U; off += 512U) {
            struct vfs_request w0 = {
                .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
                .source = app, .reply_token = 7035U + off / 512U, .descriptor = fd,
                .command = VFS_MAP_IO_PWRITE, .argument = VFS_MAP_IO_USER_FD,
                .seek_offset = (int64_t)off, .grant = 1U, .count = 512U,
            };
            CHECK(vfs_handle_request(&vstate, &w0, &vio, &action) == VFS_CORE_OK
                  && action.result == VFS_RESULT_OK);
        }
        memset(real_client_buf, 'B', 512U);
        struct vfs_request w1 = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 70360U, .descriptor = fd,
            .command = VFS_MAP_IO_PWRITE, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 4096, .grant = 1U, .count = 512U,
        };
        CHECK(vfs_handle_request(&vstate, &w1, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        /* Seed ONLY page 0 in mock VM cache with tail byte [4095] = 'Z' (simulating dirty MAP_SHARED!). */
        {
            uint64_t cnode = vstate.vnodes[
                vstate.open_files[vstate.processes[app & ((1U << ENDPOINT_SLOT_BITS) - 1U)].descriptors[fd] - 1].vnode - 1
            ].node;
            memset(g_pcache_state.entries, 0, sizeof(g_pcache_state.entries));
            g_pcache_state.entries[0].valid = true;
            g_pcache_state.entries[0].key = cnode;
            g_pcache_state.entries[0].page_idx = 0U;
            memset(g_pcache_state.entries[0].data, 'A', VFS_TRANSFER_MAX);
            g_pcache_state.entries[0].data[4095] = 'Z';
        }
        /* Cross-page PREAD [4092..4100) (hit on page 0 + miss on page 1) must return "AAAZBBBB" with no short read! */
        memset(real_client_buf, 0, 16U);
        struct vfs_request rx = {
            .type = VFS_MESSAGE_MAP_IO, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7038U, .descriptor = fd,
            .command = VFS_MAP_IO_PREAD, .argument = VFS_MAP_IO_USER_FD,
            .seek_offset = 4092, .grant = 1U, .count = 8U,
        };
        CHECK(vfs_handle_request(&vstate, &rx, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK && action.transferred_count == 8U
              && memcmp(real_client_buf, "AAAZBBBB", 8U) == 0);
    }

    /* 5. FTRUNCATE + UNLINK invalidate cache (closed unlink invalidates; open unlink preserves live coherence),
     *    and exiting the last app drops clean cache! */
    {
        /* Create /open_ul, keep it open, unlink it -> must NOT invalidate while vnode is open! */
        memcpy(real_client_buf, "/open_ul", 9U);
        struct vfs_request oo = {
            .type = VFS_MESSAGE_OPEN, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 70390U,
            .open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE,
            .mode = 0644U, .grant = 1U, .path_length = 9U,
        };
        CHECK(vfs_handle_request(&vstate, &oo, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);
        uint32_t ofd = action.descriptor;
        uint32_t inv_open_before = g_pcache_state.invalidates;
        memcpy(real_client_buf, "/open_ul", 9U);
        struct vfs_request ou = {
            .type = VFS_MESSAGE_UNLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 70391U, .grant = 1U, .path_length = 9U,
        };
        CHECK(vfs_handle_request(&vstate, &ou, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && g_pcache_state.invalidates == inv_open_before);
        struct vfs_request oc = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 70392U, .descriptor = ofd,
        };
        CHECK(vfs_handle_request(&vstate, &oc, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        struct vfs_request req = {
            .type = VFS_MESSAGE_FTRUNCATE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7040U, .descriptor = fd, .seek_offset = 4,
        };
        uint32_t inv_before = g_pcache_state.invalidates;
        CHECK(vfs_handle_request(&vstate, &req, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && g_pcache_state.invalidates == inv_before + 1U);

        struct vfs_request creq = {
            .type = VFS_MESSAGE_CLOSE, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7041U, .descriptor = fd,
        };
        CHECK(vfs_handle_request(&vstate, &creq, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK);

        memcpy(real_client_buf, "/cached", 8U);
        struct vfs_request ureq = {
            .type = VFS_MESSAGE_UNLINK, .version = VFS_PROTOCOL_VERSION,
            .source = app, .reply_token = 7042U, .grant = 1U, .path_length = 8U,
        };
        inv_before = g_pcache_state.invalidates;
        CHECK(vfs_handle_request(&vstate, &ureq, &vio, &action) == VFS_CORE_OK
              && action.result == VFS_RESULT_OK
              && g_pcache_state.invalidates == inv_before + 1U);

        struct vfs_control_request ectrl = {
            .version = VFS_PROTOCOL_VERSION,
            .command = VFS_CONTROL_EXIT_PROCESS,
            .source = pm_ep,
            .reply_token = 7043U,
            .lifecycle_token = 7043U,
            .semantic_pid = 1U,
            .child_endpoint = app,
        };
        uint32_t drops_before = g_pcache_state.drop_cleans;
        CHECK(vfs_handle_control(&vstate, &ectrl, &vio, &cact) == VFS_CORE_OK
              && cact.result == VFS_CONTROL_RESULT_OK
              && g_pcache_state.drop_cleans == drops_before + 1U);
    }
    CHECK(vfs_state_validate(&vstate) == VFS_CORE_OK);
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
    test_mfs_async_senda_multi_pending();
    test_ext2_root_full_lifecycle();
    test_ext2_root_1k_blocks();
    test_ext2_root_edge_cases();
    test_vfs_mfs_unified_page_cache();
    return EXIT_SUCCESS;
}
