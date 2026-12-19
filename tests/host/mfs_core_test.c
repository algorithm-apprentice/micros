#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "tests/host/mfs_test.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "micros/blk.h"
#include "user/posix_tool_utils/tu_core.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static struct mfs_state state;
static struct mfs_test_disk disk;
static struct mfs_backend backend;
static struct micros_ipc_message reply;
static const struct mfs_test_node no_node;

static enum mfs_result simple(uint32_t type, struct mfs_test_node node)
{
    struct micros_ipc_message request = mfs_test_request(type, node);

    return mfs_test_call(&state, &backend, &request, &reply);
}

static enum mfs_result name_call(uint32_t type, struct mfs_test_node dir, char *name)
{
    struct micros_ipc_message request = mfs_test_request(type, dir);

    disk.grants[1] = (struct mfs_test_grant){name, strlen(name), MICROS_GRANT_PERMISSION_READ};
    mfs_test_put32(&request.payload[16], 1);
    mfs_test_put32(&request.payload[20], (uint32_t)strlen(name));
    if (type == MFS_MESSAGE_CREATE || type == MFS_MESSAGE_MKDIR) {
        mfs_test_put32(&request.payload[4], 0751);
        mfs_test_put32(&request.payload[24], 42);
        mfs_test_put32(&request.payload[28], 43);
        mfs_test_put64(&request.payload[32], 1234);
    }
    return mfs_test_call(&state, &backend, &request, &reply);
}

static enum mfs_result transfer(
    uint32_t type, struct mfs_test_node node, uint64_t offset, void *bytes, uint32_t length,
    uint32_t permission
)
{
    struct micros_ipc_message request = mfs_test_request(type, node);

    disk.grants[1] = (struct mfs_test_grant){bytes, length, permission};
    mfs_test_put64(&request.payload[16], offset);
    mfs_test_put32(&request.payload[24], length);
    mfs_test_put32(&request.payload[28], 1);
    mfs_test_put64(&request.payload[32], 4321);
    return mfs_test_call(&state, &backend, &request, &reply);
}

static struct micros_mfs_stat stat_node(struct mfs_test_node node)
{
    struct micros_mfs_stat info;
    struct micros_ipc_message request = mfs_test_request(MFS_MESSAGE_STAT, node);

    disk.grants[1] = (struct mfs_test_grant){&info, sizeof(info), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(&request.payload[16], 1);
    mfs_test_put32(&request.payload[20], sizeof(info));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    return info;
}

static enum mfs_result link_node(struct mfs_test_node root, struct mfs_test_node file)
{
    char name[] = "alias";
    struct micros_ipc_message request = mfs_test_request(MFS_MESSAGE_LINK, root);

    disk.grants[1] = (struct mfs_test_grant){name, sizeof(name) - 1, MICROS_GRANT_PERMISSION_READ};
    mfs_test_put32(request.payload + 16, file.ino);
    mfs_test_put32(request.payload + 20, file.generation);
    mfs_test_put32(request.payload + 24, 1);
    mfs_test_put32(request.payload + 28, sizeof(name) - 1);
    return mfs_test_call(&state, &backend, &request, &reply);
}

static enum mfs_result lock_range(
    struct mfs_test_node file, uint32_t op, uint32_t owner, uint32_t type,
    uint64_t start, uint64_t length
)
{
    struct micros_ipc_message request = mfs_test_request(MFS_MESSAGE_LOCK, file);

    mfs_test_put32(request.payload + 4, op);
    mfs_test_put32(request.payload + 16, owner);
    mfs_test_put32(request.payload + 20, type);
    mfs_test_put64(request.payload + 24, start);
    mfs_test_put64(request.payload + 32, length);
    return mfs_test_call(&state, &backend, &request, &reply);
}

static void test_orphan_recovery_and_sparse_io(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    struct mfs_test_node orphan;
    struct micros_mfs_stat info;
    struct micros_ipc_message request;
    const uint64_t start = (uint64_t)MFS_DIRECT_BLOCKS * MFS_BLOCK_SIZE - 3;
    uint8_t pattern[] = {1, 9, 17, 42, 73, 128, 255};
    uint8_t bytes[16];

    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    request = mfs_test_request(MFS_MESSAGE_MKFS, no_node);
    request.source += UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS;
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_CALLER);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_NOT_FOUND);
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
    CHECK(root.ino == MFS_ROOT_INODE && root.generation != 0);
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "data") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    {
        size_t dirent = 2 * MFS_DIRENT_SIZE;
        uint8_t *root_block = disk.live[MFS_FIRST_DATA_BLOCK];

        mfs_test_put32(root_block + dirent, UINT32_MAX);
        mfs_invalidate_cache(&state);
        CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "data") == MFS_RESULT_CORRUPT);
        mfs_test_put32(root_block + dirent, file.ino);
        mfs_invalidate_cache(&state);
    }
    CHECK(transfer(MFS_MESSAGE_WRITE, file, start, pattern, sizeof(pattern),
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_GRANT);
    CHECK(stat_node(file).size == 0);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, start, pattern, sizeof(pattern),
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    info = stat_node(file);
    CHECK(info.uid == 42 && info.gid == 43 && info.mtime == 4321);
    CHECK(info.size == start + sizeof(pattern));
    {
        uint8_t *inode = disk.live[MFS_INODE_TABLE_BLOCK] + file.ino * sizeof(struct mfs_disk_inode);
        uint32_t indirect = mfs_test_get32(inode + offsetof(struct mfs_disk_inode, indirect));
        uint32_t previous = mfs_test_get32(disk.live[indirect]);

        mfs_test_put32(disk.live[indirect], MFS_ZMAP_BLOCK);
        mfs_invalidate_cache(&state);
        request = mfs_test_request(MFS_MESSAGE_TRUNCATE, file);
        CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_CORRUPT);
        CHECK(transfer(MFS_MESSAGE_READ, file, start, bytes, sizeof(bytes),
            MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_CORRUPT);
        mfs_test_put32(disk.live[indirect], previous);
        mfs_invalidate_cache(&state);
        CHECK(stat_node(file).size == start + sizeof(pattern));
    }

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "orphan") == MFS_RESULT_OK);
    orphan = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, orphan, 0, pattern, sizeof(pattern),
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "orphan") == MFS_RESULT_OK);
    CHECK(stat_node(orphan).nlink == 0);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_BUSY);
    CHECK(simple(MFS_MESSAGE_FSYNC, file) == MFS_RESULT_OK);

    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == MFS_MOUNT_FLAG_RECOVERED);
    CHECK(mfs_test_get64(&reply.payload[24]) == 1);
    CHECK(mfs_test_get64(&reply.payload[32]) == 1);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "orphan") == MFS_RESULT_NOT_FOUND);
    CHECK(transfer(MFS_MESSAGE_READ, orphan, 0, bytes, sizeof(bytes),
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_NODE);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "data") == MFS_RESULT_OK);
    CHECK(mfs_test_reply_node(&reply).generation == file.generation);
    memset(bytes, 255, sizeof(bytes));
    CHECK(transfer(MFS_MESSAGE_READ, file, start - 2, bytes, sizeof(bytes),
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[12]) == sizeof(pattern) + 2);
    CHECK(bytes[0] == 0 && bytes[1] == 0 && bytes[9] == 255);
    CHECK(memcmp(bytes + 2, pattern, sizeof(pattern)) == 0);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);

    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == 0);
}

static void test_metadata_and_links(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    struct mfs_test_node symlink;
    struct micros_mfs_stat info;
    struct micros_ipc_message request;
    uint8_t data[] = {7, 8, 9, 10};
    uint8_t bytes[sizeof(data)];
    char name[] = "pointer";
    char target[] = "../data";
    struct mfs_dirent records[2];

    root = mfs_test_reply_node(&reply);
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_BUSY);
    CHECK(name_call(MFS_MESSAGE_CREATE, root, ".") == MFS_RESULT_MALFORMED);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "data") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    CHECK(link_node(root, file) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "data") == MFS_RESULT_OK);
    CHECK(stat_node(file).nlink == 1);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, 0, data, sizeof(data),
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    request = mfs_test_request(MFS_MESSAGE_TRUNCATE, file);
    mfs_test_put64(request.payload + 16, 1);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    mfs_test_put64(request.payload + 16, sizeof(data));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_READ, file, 0, bytes, sizeof(bytes),
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(bytes[0] == data[0] && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0);
    CHECK(stat_node(file).blocks == 8);

    request = mfs_test_request(MFS_MESSAGE_SETATTR, file);
    mfs_test_put32(request.payload + 4, MFS_SETATTR_ALL_MASK);
    mfs_test_put32(request.payload + 16, 0640);
    mfs_test_put32(request.payload + 20, 33);
    mfs_test_put32(request.payload + 24, 44);
    mfs_test_put64(request.payload + 32, 55);
    mfs_test_put64(request.payload + 40, 66);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    info = stat_node(file);
    CHECK(info.mode == (MFS_MODE_REGULAR | 0640));
    CHECK(info.uid == 33 && info.gid == 44 && info.atime == 55 && info.mtime == 66);

    request = mfs_test_request(MFS_MESSAGE_SETATTR, file);
    mfs_test_put32(
        request.payload + 4,
        MFS_SETATTR_ATIME | MFS_SETATTR_MTIME | MFS_SETATTR_CTIME
    );
    mfs_test_put64(request.payload + 16, 88);
    mfs_test_put64(request.payload + 32, 11);
    mfs_test_put64(request.payload + 40, 66);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    info = stat_node(file);
    CHECK(info.atime == 11 && info.mtime == 66 && info.ctime == 88);
    /* Combining CTIME with MODE/UID/GID or non-zero payload[24..27] is MALFORMED. */
    mfs_test_put32(request.payload + 4, MFS_SETATTR_CTIME | MFS_SETATTR_MODE);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_MALFORMED);
    mfs_test_put32(request.payload + 4, MFS_SETATTR_CTIME);
    mfs_test_put32(request.payload + 24, 1);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_MALFORMED);

    request = mfs_test_request(MFS_MESSAGE_SYMLINK, root);
    disk.grants[1] = (struct mfs_test_grant){name, sizeof(name) - 1, MICROS_GRANT_PERMISSION_READ};
    disk.grants[2] = (struct mfs_test_grant){target, sizeof(target) - 1, MICROS_GRANT_PERMISSION_READ};
    mfs_test_put32(request.payload + 16, 1);
    mfs_test_put32(request.payload + 20, sizeof(name) - 1);
    mfs_test_put32(request.payload + 24, 2);
    mfs_test_put32(request.payload + 28, sizeof(target) - 1);
    mfs_test_put64(request.payload + 40, 77);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    symlink = mfs_test_reply_node(&reply);
    CHECK(stat_node(symlink).ctime == 77);
    request = mfs_test_request(MFS_MESSAGE_READLINK, symlink);
    disk.grants[1] = (struct mfs_test_grant){bytes, sizeof(bytes), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(request.payload + 16, 1);
    mfs_test_put32(request.payload + 20, sizeof(bytes));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK(memcmp(bytes, target, sizeof(bytes)) == 0);
    CHECK(mfs_test_get32(reply.payload + 12) == sizeof(bytes));

    request = mfs_test_request(MFS_MESSAGE_GETDENTS, root);
    disk.grants[1] = (struct mfs_test_grant){records, sizeof(records), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(request.payload + 20, 1);
    mfs_test_put32(request.payload + 24, sizeof(records));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK(records[0].name_len == 1 && records[1].name_len == 2);
    mfs_test_put32(request.payload + 16, mfs_test_get32(reply.payload + 16));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK((records[0].inode == file.ino && records[1].inode == symlink.ino)
        || (records[1].inode == file.ino && records[0].inode == symlink.ino));

    CHECK(lock_range(file, MFS_LOCK_OP_SETLK, 1, MFS_LOCK_WRLCK, 2, 0) == MFS_RESULT_OK);
    CHECK(lock_range(file, MFS_LOCK_OP_SETLK, 1, MFS_LOCK_UNLCK, 4, 2) == MFS_RESULT_OK);
    CHECK(lock_range(file, MFS_LOCK_OP_GETLK, 2, MFS_LOCK_RDLCK, 4, 2) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(reply.payload + 12) == MFS_LOCK_UNLCK);
    CHECK(lock_range(file, MFS_LOCK_OP_SETLK, 2, MFS_LOCK_RDLCK, 6, 2) == MFS_RESULT_LOCKED);
    CHECK(lock_range(file, MFS_LOCK_OP_SETLK, 2, MFS_LOCK_RDLCK, 4, 2) == MFS_RESULT_OK);
    CHECK(lock_range(file, MFS_LOCK_OP_SETLK, 1, MFS_LOCK_UNLCK, 0, 0) == MFS_RESULT_OK);
    CHECK(lock_range(file, MFS_LOCK_OP_GETLK, 1, MFS_LOCK_WRLCK, 0, 0) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(reply.payload + 16) == 2);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, symlink) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_EXISTS);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "alias") == MFS_RESULT_OK);
    CHECK(stat_node(file).mtime == 66 && stat_node(file).ctime == 88);
    CHECK(lock_range(file, MFS_LOCK_OP_GETLK, 1, MFS_LOCK_WRLCK, 0, 0) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(reply.payload + 12) == MFS_LOCK_UNLCK);
}

static void test_mount_refuses_invalid_ownership(void)
{
    unsigned char *root_block = disk.stable[MFS_FIRST_DATA_BLOCK];
    unsigned char *root_inode = disk.stable[MFS_INODE_TABLE_BLOCK] + sizeof(struct mfs_disk_inode);
    uint32_t root_physical = mfs_test_get32(root_inode + offsetof(struct mfs_disk_inode, direct));

    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    disk.read_error_block = root_physical;
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_IO);
    disk.read_error_block = SIZE_MAX;
    mfs_test_put32(root_block + MFS_DIRENT_SIZE, MFS_INODE_CAPACITY);
    mfs_test_reboot(&disk);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_CORRUPT);
    mfs_test_put32(root_block + MFS_DIRENT_SIZE, MFS_ROOT_INODE);
    mfs_test_put32(root_inode + offsetof(struct mfs_disk_inode, direct), MFS_ZMAP_BLOCK);
    mfs_test_reboot(&disk);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_CORRUPT);
    mfs_test_put32(root_inode + offsetof(struct mfs_disk_inode, direct), root_physical);
    mfs_test_reboot(&disk);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
}

static void test_duplicate_names_across_directory_blocks(void)
{
    struct mfs_test_node root = mfs_test_reply_node(&reply);
    uint8_t *root_inode = disk.stable[MFS_INODE_TABLE_BLOCK] + sizeof(struct mfs_disk_inode);
    uint32_t first;
    uint32_t second;
    struct mfs_dirent entry;

    for (unsigned i = 0; i < MFS_DIRENTS_PER_BLOCK; ++i) {
        char name[16];

        (void)snprintf(name, sizeof(name), "entry-%u", i);
        CHECK(name_call(MFS_MESSAGE_CREATE, root, name) == MFS_RESULT_OK);
        CHECK(simple(MFS_MESSAGE_PUTNODE, mfs_test_reply_node(&reply)) == MFS_RESULT_OK);
    }
    first = mfs_test_get32(root_inode + offsetof(struct mfs_disk_inode, direct));
    second = mfs_test_get32(root_inode + offsetof(struct mfs_disk_inode, direct) + sizeof(uint32_t));
    CHECK(first >= MFS_FIRST_DATA_BLOCK && second > first && second < MFS_TEST_BLOCKS);
    memcpy(&entry, disk.stable[second], sizeof(entry));
    CHECK(entry.inode != 0);
    for (unsigned clean = 0; clean < 2; ++clean) {
        if (clean) {
            mfs_test_reboot(&disk);
            CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
            CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
        }
        memcpy(disk.stable[second] + offsetof(struct mfs_dirent, name_len),
            disk.stable[first] + 2 * MFS_DIRENT_SIZE + offsetof(struct mfs_dirent, name_len),
            sizeof(entry) - offsetof(struct mfs_dirent, name_len));
        mfs_test_reboot(&disk);
        CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
        CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_CORRUPT);
        memcpy(disk.stable[second], &entry, sizeof(entry));
    }
}

static void test_sparse_growth_clears_imported_tail(uint64_t write_offset)
{
    uint8_t first = 'a';
    uint8_t last = 'z';
    uint8_t bytes[MFS_BLOCK_SIZE];

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    struct mfs_test_node root = mfs_test_reply_node(&reply);

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "tail") == MFS_RESULT_OK);
    struct mfs_test_node file = mfs_test_reply_node(&reply);

    CHECK(transfer(MFS_MESSAGE_WRITE, file, 0, &first, 1,
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);

    /* An imported clean volume may carry arbitrary bytes past the logical EOF. */
    const uint8_t *inode = disk.stable[MFS_INODE_TABLE_BLOCK]
        + file.ino * sizeof(struct mfs_disk_inode);
    uint32_t allocated = mfs_test_get32(inode + offsetof(struct mfs_disk_inode, direct));

    CHECK(allocated >= MFS_FIRST_DATA_BLOCK && allocated < MFS_TEST_BLOCKS);
    memset(disk.stable[allocated] + 1, 0xa5, MFS_BLOCK_SIZE - 1);
    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "tail") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, write_offset, &last, 1,
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    struct micros_mfs_stat info = stat_node(file);

    unsigned data_blocks = write_offset < MFS_BLOCK_SIZE ? 1U : 2U;
    CHECK(info.size == write_offset + 1 && info.blocks == data_blocks * (MFS_BLOCK_SIZE / BLK_SECTOR_SIZE));
    for (uint64_t offset = 0; offset <= write_offset; offset += sizeof(bytes)) {
        uint32_t length = (uint32_t)(write_offset + 1 - offset);
        if (length > sizeof(bytes)) {
            length = sizeof(bytes);
        }
        CHECK(transfer(MFS_MESSAGE_READ, file, offset, bytes, length,
            MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
        for (uint32_t i = 0; i < length; ++i) {
            uint64_t position = offset + i;
            CHECK(bytes[i] == (position == 0 ? first : position == write_offset ? last : 0));
        }
    }
}

static void test_fifo_persistence_and_rejection(void)
{
    struct mfs_test_node root;
    struct mfs_test_node fifo;
    struct micros_mfs_stat info;
    struct micros_ipc_message request;
    uint8_t byte = 'x';

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    CHECK(name_call(MFS_MESSAGE_MKFIFO, root, "myfifo") == MFS_RESULT_OK);
    fifo = mfs_test_reply_node(&reply);
    info = stat_node(fifo);
    CHECK((info.mode & MICROS_MFS_MODE_TYPE_MASK) == MICROS_MFS_MODE_FIFO
        && info.size == 0 && info.blocks == 0 && info.nlink == 1);
    CHECK(transfer(MFS_MESSAGE_READ, fifo, 0, &byte, 1,
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_INVALID_OP);
    CHECK(transfer(MFS_MESSAGE_WRITE, fifo, 0, &byte, 1,
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_INVALID_OP);
    request = mfs_test_request(MFS_MESSAGE_TRUNCATE, fifo);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_INVALID_OP);
    CHECK(simple(MFS_MESSAGE_PUTNODE, fifo) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);

    /* Reboot and remount: FIFO survives cleanly and passes recovery validation! */
    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "myfifo") == MFS_RESULT_OK);
    fifo = mfs_test_reply_node(&reply);
    CHECK((stat_node(fifo).mode & MICROS_MFS_MODE_TYPE_MASK) == MICROS_MFS_MODE_FIFO);
    CHECK(simple(MFS_MESSAGE_PUTNODE, fifo) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_RMDIR, root, "myfifo") == MFS_RESULT_NOT_DIRECTORY);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "myfifo") == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "myfifo") == MFS_RESULT_NOT_FOUND);

    /* Socket node persistence, reboot recovery, and regular-file I/O rejection. */
    CHECK(name_call(MFS_MESSAGE_MKSOCK, root, "mysock") == MFS_RESULT_OK);
    fifo = mfs_test_reply_node(&reply);
    info = stat_node(fifo);
    CHECK((info.mode & MICROS_MFS_MODE_TYPE_MASK) == MFS_MODE_SOCKET
        && info.size == 0 && info.blocks == 0 && info.nlink == 1);
    CHECK(transfer(MFS_MESSAGE_READ, fifo, 0, &byte, 1,
        MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_INVALID_OP);
    CHECK(transfer(MFS_MESSAGE_WRITE, fifo, 0, &byte, 1,
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_INVALID_OP);
    request = mfs_test_request(MFS_MESSAGE_TRUNCATE, fifo);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_INVALID_OP);
    CHECK(simple(MFS_MESSAGE_PUTNODE, fifo) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);

    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "mysock") == MFS_RESULT_OK);
    fifo = mfs_test_reply_node(&reply);
    CHECK((stat_node(fifo).mode & MICROS_MFS_MODE_TYPE_MASK) == MFS_MODE_SOCKET);
    CHECK(simple(MFS_MESSAGE_PUTNODE, fifo) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_RMDIR, root, "mysock") == MFS_RESULT_NOT_DIRECTORY);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "mysock") == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "mysock") == MFS_RESULT_NOT_FOUND);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
}

static void test_statvfs_live_accounting(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    uint8_t buf[MFS_BLOCK_SIZE];
    uint32_t bsize;
    uint32_t namemax;
    uint32_t fsid;
    uint32_t total_blocks;
    uint32_t free_before;
    uint32_t free_after;
    uint32_t total_files;
    uint32_t ffree_before;
    uint32_t ffree_after;

    memset(&disk, 0, sizeof(disk));
    memset(buf, 0x42, sizeof(buf));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    CHECK(simple(MFS_MESSAGE_STATVFS, no_node) == MFS_RESULT_OK);
    bsize = mfs_test_get32(&reply.payload[12]);
    namemax = mfs_test_get32(&reply.payload[16]);
    fsid = mfs_test_get32(&reply.payload[20]);
    total_blocks = (uint32_t)mfs_test_get64(&reply.payload[24]);
    free_before = (uint32_t)(mfs_test_get64(&reply.payload[24]) >> 32);
    total_files = (uint32_t)mfs_test_get64(&reply.payload[32]);
    ffree_before = (uint32_t)(mfs_test_get64(&reply.payload[32]) >> 32);
    CHECK(bsize == MFS_BLOCK_SIZE && namemax == MICROS_MFS_NAME_MAX
        && fsid == MFS_FSID && total_blocks > 0 && free_before < total_blocks
        && total_files == MFS_INODE_CAPACITY - 1U
        && ffree_before == total_files - 1U);

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "blkfile") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, 0, buf, sizeof(buf),
        MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);

    CHECK(simple(MFS_MESSAGE_STATVFS, no_node) == MFS_RESULT_OK);
    free_after = (uint32_t)(mfs_test_get64(&reply.payload[24]) >> 32);
    ffree_after = (uint32_t)(mfs_test_get64(&reply.payload[32]) >> 32);
    CHECK(free_after + 1U == free_before && ffree_after + 1U == ffree_before);

    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "blkfile") == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_STATVFS, no_node) == MFS_RESULT_OK);
    CHECK((uint32_t)(mfs_test_get64(&reply.payload[24]) >> 32) == free_before
        && (uint32_t)(mfs_test_get64(&reply.payload[32]) >> 32) == ffree_before);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
}

static void test_double_indirect_sparse_truncate_and_recovery(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    struct micros_ipc_message request;
    uint32_t free_before;
    uint8_t p0[8] = "DIRECT0!";
    uint8_t p1[8] = "SINGLE1!";
    uint8_t p2[8] = "DIND_L0!";
    uint8_t p3[8] = "DIND_L1!";
    uint8_t buf[16];
    const uint64_t off0 = 0;
    const uint64_t off1 = (uint64_t)MFS_DIRECT_BLOCKS * MFS_BLOCK_SIZE;
    const uint64_t off2 = (uint64_t)MFS_SINGLE_INDIRECT_END * MFS_BLOCK_SIZE;
    const uint64_t off3 = (uint64_t)(MFS_SINGLE_INDIRECT_END + MFS_INDIRECT_ENTRIES + 5U)
        * MFS_BLOCK_SIZE;

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
    CHECK(simple(MFS_MESSAGE_STATVFS, no_node) == MFS_RESULT_OK);
    free_before = (uint32_t)(mfs_test_get64(&reply.payload[24]) >> 32);

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "huge") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, off0, p0, sizeof(p0), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, off1, p1, sizeof(p1), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, off2, p2, sizeof(p2), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, off3, p3, sizeof(p3), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    /* 4 data + 1 single-indirect + 1 dindirect + 2 L2 indirect = 8 blocks = 64 sectors. */
    CHECK(stat_node(file).blocks == 8U * (MFS_BLOCK_SIZE / BLK_SECTOR_SIZE));
    CHECK(stat_node(file).size == off3 + sizeof(p3));

    /* Dirty reboot: recovery must walk dindirect + both L2 indirect blocks cleanly. */
    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == MFS_MOUNT_FLAG_RECOVERED);
    root = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "huge") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);

    CHECK(transfer(MFS_MESSAGE_READ, file, off0, buf, sizeof(p0), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(memcmp(buf, p0, sizeof(p0)) == 0);
    CHECK(transfer(MFS_MESSAGE_READ, file, off1, buf, sizeof(p1), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(memcmp(buf, p1, sizeof(p1)) == 0);
    CHECK(transfer(MFS_MESSAGE_READ, file, off2, buf, sizeof(p2), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(memcmp(buf, p2, sizeof(p2)) == 0);
    CHECK(transfer(MFS_MESSAGE_READ, file, off3, buf, sizeof(p3), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(memcmp(buf, p3, sizeof(p3)) == 0);
    /* Sparse hole inside double-indirect reads as zero. */
    memset(buf, 0xaa, sizeof(buf));
    CHECK(transfer(MFS_MESSAGE_READ, file, off2 + MFS_BLOCK_SIZE, buf, 8, MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    for (size_t i = 0; i < 8; ++i) CHECK(buf[i] == 0);

    /* Partial truncate: drops L1[1] + data block at off3, keeps L1[0] + off2. */
    request = mfs_test_request(MFS_MESSAGE_TRUNCATE, file);
    mfs_test_put64(request.payload + 16, off2 + sizeof(p2));
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK(stat_node(file).blocks == 6U * (MFS_BLOCK_SIZE / BLK_SECTOR_SIZE));
    CHECK(transfer(MFS_MESSAGE_READ, file, off2, buf, sizeof(p2), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(memcmp(buf, p2, sizeof(p2)) == 0);

    /* Full truncate to 0: releases dindirect, L1[0], indirect, and all data blocks. */
    mfs_test_put64(request.payload + 16, 0);
    CHECK(mfs_test_call(&state, &backend, &request, &reply) == MFS_RESULT_OK);
    CHECK(stat_node(file).blocks == 0);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "huge") == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_STATVFS, no_node) == MFS_RESULT_OK);
    CHECK((uint32_t)(mfs_test_get64(&reply.payload[24]) >> 32) == free_before);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
}

static void test_lru_data_block_cache_coherency(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    uint8_t page[MFS_BLOCK_SIZE];
    uint8_t out[MFS_BLOCK_SIZE];
    uint64_t hits_before;
    uint64_t misses_before;

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "cached") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    /* Write capacity+4 distinct blocks to exercise LRU eviction and commit refresh. */
    const uint32_t total_blocks = MFS_DATA_CACHE_SLOTS + 4U;
    for (uint32_t b = 0; b < total_blocks; ++b) {
        memset(page, (int)(0x30U + b), sizeof(page));
        CHECK(transfer(MFS_MESSAGE_WRITE, file, (uint64_t)b * MFS_BLOCK_SIZE,
                       page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    }
    /* Hot trailing blocks are resident from install_edits; repeated reads must hit cache! */
    hits_before = state.cache_hits;
    misses_before = state.cache_misses;
    for (uint32_t b = MFS_DATA_CACHE_SLOTS; b < total_blocks; ++b) {
        CHECK(transfer(MFS_MESSAGE_READ, file, (uint64_t)b * MFS_BLOCK_SIZE,
                       out, sizeof(out), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
        CHECK(out[0] == (uint8_t)(0x30U + b) && out[MFS_BLOCK_SIZE - 1] == (uint8_t)(0x30U + b));
    }
    CHECK(state.cache_hits > hits_before && state.cache_misses == misses_before);

    /* Cold block 0 was evicted by the trailing blocks; reading it causes a miss, then a second read hits! */
    misses_before = state.cache_misses;
    CHECK(transfer(MFS_MESSAGE_READ, file, 0, out, sizeof(out), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(out[0] == 0x30U && state.cache_misses > misses_before);
    hits_before = state.cache_hits;
    misses_before = state.cache_misses;
    CHECK(transfer(MFS_MESSAGE_READ, file, 0, out, sizeof(out), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(state.cache_hits > hits_before && state.cache_misses == misses_before);

    /* Overwriting a cached block must immediately refresh cached bytes. */
    memset(page, 0xee, sizeof(page));
    CHECK(transfer(MFS_MESSAGE_WRITE, file, 0, page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_READ, file, 0, out, sizeof(out), MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
    CHECK(out[0] == 0xee && out[MFS_BLOCK_SIZE - 1] == 0xee);

    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
    for (size_t i = 0; i < MFS_DATA_CACHE_SLOTS; ++i) {
        CHECK(!state.data_cache[i].valid);
    }
}

static void test_scaled_inodes_and_batched_recovery(void)
{
    struct mfs_test_node root;
    struct mfs_test_node pinned[15];
    uint8_t b = 'A';
    uint8_t out = 0;

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    /* Create 450 files (> 128 old inode cap, spanning 15 distinct inode-table blocks > 12 journal slots). */
    for (unsigned i = 0; i < 450U; ++i) {
        char name[16];
        struct mfs_test_node node;

        (void)snprintf(name, sizeof(name), "f%03u", i);
        CHECK(name_call(MFS_MESSAGE_CREATE, root, name) == MFS_RESULT_OK);
        node = mfs_test_reply_node(&reply);
        if (i % 32U == 0U && i / 32U < 15U) {
            pinned[i / 32U] = node;
            CHECK(transfer(MFS_MESSAGE_WRITE, node, 0, &b, 1, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
        } else {
            CHECK(simple(MFS_MESSAGE_PUTNODE, node) == MFS_RESULT_OK);
        }
    }
    /* Dirty pending_atime across 15 distinct inode-table blocks (> MICROS_MFS_JOURNAL_SLOTS=12). */
    for (unsigned k = 0; k < 15U; ++k) {
        CHECK(transfer(MFS_MESSAGE_READ, pinned[k], 0, &out, 1, MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
        CHECK(out == 'A');
    }
    CHECK(simple(MFS_MESSAGE_FSYNC, no_node) == MFS_RESULT_OK);
    CHECK(state.pending_atime == 0);

    /* Unlink 15 open files across 15 distinct inode-table blocks, then cut power to test batched reconcile! */
    for (unsigned k = 0; k < 15U; ++k) {
        char name[16];
        (void)snprintf(name, sizeof(name), "f%03u", k * 32U);
        CHECK(name_call(MFS_MESSAGE_UNLINK, root, name) == MFS_RESULT_OK);
    }
    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == MFS_MOUNT_FLAG_RECOVERED);
    CHECK(mfs_test_get64(&reply.payload[24]) == 15U); /* All 15 orphans reclaimed across >12 inode blocks! */
    CHECK(mfs_test_get64(&reply.payload[32]) == 15U); /* All 15 data blocks reclaimed! */
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
}

static void test_mkfs_and_fsck_mfs_server_interop(void)
{
    char tmpl[] = "/tmp/micros_mfs_interop_XXXXXX";
    int tfd = mkstemp(tmpl);
    struct mfs_test_node root;
    struct mfs_test_node sub;
    struct mfs_test_node f1;
    struct mfs_test_node f2;
    struct mfs_test_node f3;
    struct mfs_test_node lf;
    struct mfs_test_node rec;
    uint8_t buf[64];

    CHECK(tfd >= 0);
    CHECK(close(tfd) == 0);

    /* 1. Format with userland mkfs.mfs (-f because mkstemp created an empty file, test without -f first!) */
    {
        char blocks_arg[16];
        char *av_mk[] = {"mkfs.mfs", "-q", "-b", blocks_arg, tmpl, NULL};

        (void)snprintf(blocks_arg, sizeof(blocks_arg), "%u", (unsigned)MFS_TEST_BLOCKS);
        CHECK(tu_cmd_mkfs_mfs(5, av_mk) == 0);
    }
    /* Load mkfs.mfs image directly into real servers/mfs/ disk and MOUNT cleanly. */
    memset(&disk, 0, sizeof(disk));
    {
        FILE *fp = fopen(tmpl, "rb");

        CHECK(fp != NULL);
        CHECK(fread(disk.live, MFS_BLOCK_SIZE, MFS_TEST_BLOCKS, fp) == MFS_TEST_BLOCKS);
        CHECK(fclose(fp) == 0);
        memcpy(disk.stable, disk.live, sizeof(disk.live));
    }
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == 0U); /* Clean mount, zero recovery needed. */
    root = mfs_test_reply_node(&reply);

    /* 2. Populate realistic POSIX tree via servers/mfs/ (dir, regular, hardlink, sparse double-indirect, fifo, symlink). */
    CHECK(name_call(MFS_MESSAGE_MKDIR, root, "sub") == MFS_RESULT_OK);
    sub = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_CREATE, sub, "alpha") == MFS_RESULT_OK);
    f1 = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, f1, 0, "ALPHA_PAYLOAD", 13, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(link_node(root, f1) == MFS_RESULT_OK);
    {
        char sname[] = "sym";
        char stgt[] = "sub/alpha";
        struct micros_ipc_message req = mfs_test_request(MFS_MESSAGE_SYMLINK, root);

        disk.grants[1] = (struct mfs_test_grant){sname, sizeof(sname) - 1, MICROS_GRANT_PERMISSION_READ};
        disk.grants[2] = (struct mfs_test_grant){stgt, sizeof(stgt) - 1, MICROS_GRANT_PERMISSION_READ};
        mfs_test_put32(req.payload + 16, 1);
        mfs_test_put32(req.payload + 20, sizeof(sname) - 1);
        mfs_test_put32(req.payload + 24, 2);
        mfs_test_put32(req.payload + 28, sizeof(stgt) - 1);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        CHECK(simple(MFS_MESSAGE_PUTNODE, mfs_test_reply_node(&reply)) == MFS_RESULT_OK);
    }
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "orphan_me") == MFS_RESULT_OK);
    f2 = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, f2, 0, "LOST_TREASURE", 13, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "sparse") == MFS_RESULT_OK);
    f3 = mfs_test_reply_node(&reply);
    {
        uint64_t dind_off = (uint64_t)(MFS_SINGLE_INDIRECT_END + 3U) * MFS_BLOCK_SIZE;

        CHECK(transfer(MFS_MESSAGE_WRITE, f3, 0, "HEAD", 4, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
        CHECK(transfer(MFS_MESSAGE_WRITE, f3, dind_off, "TAIL", 4, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    }
    CHECK(name_call(MFS_MESSAGE_MKFIFO, root, "pipe0") == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, mfs_test_reply_node(&reply)) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, f1) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, f2) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, f3) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, sub) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);

    /* Write cleanly unmounted server image back to file -> fsck.mfs -n MUST pass with exit 0! */
    {
        FILE *fp = fopen(tmpl, "wb");

        CHECK(fp != NULL);
        CHECK(fwrite(disk.stable, MFS_BLOCK_SIZE, MFS_TEST_BLOCKS, fp) == MFS_TEST_BLOCKS);
        CHECK(fclose(fp) == 0);
    }
    {
        char *av_chk[] = {"fsck.mfs", "-n", "-q", tmpl, NULL};

        CHECK(tu_cmd_fsck_mfs(4, av_chk) == 0);
    }

    /* 3. Inject multi-fault corruption: zero the "orphan_me" dirent in root (turning f2 into an orphan),
     *    flip superblock to DIRTY + corrupt checksum, leak a zmap bit, and corrupt alpha's nlink! */
    {
        struct mfs_superblock *sb = (struct mfs_superblock *)disk.stable[0];
        struct mfs_dirent *root_ents = (struct mfs_dirent *)disk.stable[MFS_FIRST_DATA_BLOCK];
        struct mfs_disk_inode *inodes = (struct mfs_disk_inode *)disk.stable[MFS_INODE_TABLE_BLOCK];

        sb->mount_state = MICROS_MFS_STATE_DIRTY;
        sb->checksum ^= UINT64_C(0xdeadbeef);
        disk.stable[MFS_ZMAP_BLOCK][70 / 8] |= (uint8_t)(1U << (70 % 8));
        inodes[f1.ino].nlink = 9U;
        for (size_t s = 2; s < MFS_DIRENTS_PER_BLOCK; ++s) {
            if (root_ents[s].inode == f2.ino) {
                memset(&root_ents[s], 0, sizeof(root_ents[s]));
                break;
            }
        }
        FILE *fp = fopen(tmpl, "wb");

        CHECK(fp != NULL);
        CHECK(fwrite(disk.stable, MFS_BLOCK_SIZE, MFS_TEST_BLOCKS, fp) == MFS_TEST_BLOCKS);
        CHECK(fclose(fp) == 0);
    }
    {
        char *av_n[] = {"fsck.mfs", "-n", "-q", tmpl, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", tmpl, NULL};

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
    }

    /* 4. Reload fsck.mfs-repaired image into real servers/mfs/ and verify CLEAN MOUNT + /lost+found/ino_<f2>! */
    memset(&disk, 0, sizeof(disk));
    {
        FILE *fp = fopen(tmpl, "rb");

        CHECK(fp != NULL);
        CHECK(fread(disk.live, MFS_BLOCK_SIZE, MFS_TEST_BLOCKS, fp) == MFS_TEST_BLOCKS);
        CHECK(fclose(fp) == 0);
        memcpy(disk.stable, disk.live, sizeof(disk.live));
    }
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(mfs_test_get32(&reply.payload[20]) == 0U); /* Cleanly repaired -> zero recovery flags! */
    root = mfs_test_reply_node(&reply);

    /* Verify /lost+found/ino_<f2.ino> holds exact original payload! */
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "lost+found") == MFS_RESULT_OK);
    lf = mfs_test_reply_node(&reply);
    {
        char nm[32];

        (void)snprintf(nm, sizeof(nm), "ino_%u", f2.ino);
        CHECK(name_call(MFS_MESSAGE_LOOKUP, lf, nm) == MFS_RESULT_OK);
        rec = mfs_test_reply_node(&reply);
        memset(buf, 0, sizeof(buf));
        CHECK(transfer(MFS_MESSAGE_READ, rec, 0, buf, 13, MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
        CHECK(memcmp(buf, "LOST_TREASURE", 13) == 0);
        CHECK(simple(MFS_MESSAGE_PUTNODE, rec) == MFS_RESULT_OK);
    }
    /* Verify sparse double-indirect file tail survived intact! */
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "sparse") == MFS_RESULT_OK);
    f3 = mfs_test_reply_node(&reply);
    {
        uint64_t dind_off = (uint64_t)(MFS_SINGLE_INDIRECT_END + 3U) * MFS_BLOCK_SIZE;

        memset(buf, 0, sizeof(buf));
        CHECK(transfer(MFS_MESSAGE_READ, f3, dind_off, buf, 4, MICROS_GRANT_PERMISSION_WRITE) == MFS_RESULT_OK);
        CHECK(memcmp(buf, "TAIL", 4) == 0);
        CHECK(simple(MFS_MESSAGE_PUTNODE, f3) == MFS_RESULT_OK);
    }
    /* Verify hardlink ("alias" -> f1, nlink repaired to 2) and symlink ("sym" -> "sub/alpha") survived! */
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "alias") == MFS_RESULT_OK);
    f1 = mfs_test_reply_node(&reply);
    CHECK(stat_node(f1).nlink == 2U);
    CHECK(simple(MFS_MESSAGE_PUTNODE, f1) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_LOOKUP, root, "sym") == MFS_RESULT_OK);
    {
        struct mfs_test_node sym = mfs_test_reply_node(&reply);
        struct micros_ipc_message req = mfs_test_request(MFS_MESSAGE_READLINK, sym);

        memset(buf, 0, sizeof(buf));
        disk.grants[1] = (struct mfs_test_grant){buf, 9U, MICROS_GRANT_PERMISSION_WRITE};
        mfs_test_put32(req.payload + 16, 1);
        mfs_test_put32(req.payload + 20, 9U);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        CHECK(memcmp(buf, "sub/alpha", 9U) == 0);
        CHECK(simple(MFS_MESSAGE_PUTNODE, sym) == MFS_RESULT_OK);
    }
    CHECK(simple(MFS_MESSAGE_PUTNODE, lf) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
    CHECK(unlink(tmpl) == 0);
}

static void test_swap_map_and_pin_guards(void)
{
    struct mfs_test_node root;
    struct mfs_test_node swapf;
    struct mfs_test_node sparsef;
    struct mfs_test_node otherf;
    uint8_t page[MFS_BLOCK_SIZE];
    uint32_t mapped[4];
    struct micros_ipc_message req;

    memset(&disk, 0, sizeof(disk));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    /* 1. Sparse file (missing block 2) MUST be rejected by SWAP_MAP without pinning! */
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "sparse_swp") == MFS_RESULT_OK);
    sparsef = mfs_test_reply_node(&reply);
    memset(page, 0x11, sizeof(page));
    CHECK(transfer(MFS_MESSAGE_WRITE, sparsef, 0, page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(transfer(MFS_MESSAGE_WRITE, sparsef, 3U * MFS_BLOCK_SIZE, page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    req = mfs_test_request(MFS_MESSAGE_SWAP_MAP, sparsef);
    disk.grants[1] = (struct mfs_test_grant){mapped, sizeof(mapped), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(req.payload + 16, 3U);
    mfs_test_put32(req.payload + 20, 1U);
    mfs_test_put32(req.payload + 24, 12U);
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_INVALID_OP);
    CHECK(state.swap_pinned_ino == 0U);
    CHECK(simple(MFS_MESSAGE_PUTNODE, sparsef) == MFS_RESULT_OK);

    /* 2. Fully allocated 17-block swapfile (1 header + 16 swap blocks spanning direct + indirect)
     *    written sparse-tail-first (like dd seek=16 + mkswap) maps cleanly and pins inode! */
    uint32_t mapped16[16];
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "swapfile") == MFS_RESULT_OK);
    swapf = mfs_test_reply_node(&reply);
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "other") == MFS_RESULT_OK);
    otherf = mfs_test_reply_node(&reply);
    memset(page, 0, sizeof(page));
    CHECK(transfer(MFS_MESSAGE_WRITE, swapf, 16U * MFS_BLOCK_SIZE,
                   page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    for (uint32_t b = 1U; b <= 16U; ++b) {
        memset(page, (int)(0x40U + b), sizeof(page));
        CHECK(transfer(MFS_MESSAGE_WRITE, swapf, (uint64_t)b * MFS_BLOCK_SIZE,
                       page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    }
    memset(page, 0x40, sizeof(page));
    CHECK(transfer(MFS_MESSAGE_WRITE, swapf, 0U,
                   page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    memset(mapped16, 0, sizeof(mapped16));
    req = mfs_test_request(MFS_MESSAGE_SWAP_MAP, swapf);
    disk.grants[1] = (struct mfs_test_grant){mapped16, sizeof(mapped16), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(req.payload + 16, 16U);
    mfs_test_put32(req.payload + 20, 1U);
    mfs_test_put32(req.payload + 24, 64U);
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
    CHECK(state.swap_pinned_ino == swapf.ino);
    for (uint32_t i = 0; i < 16U; ++i) {
        CHECK(mapped16[i] != 0U && mapped16[i] < MFS_TEST_BLOCKS);
        for (uint32_t j = 0; j < i; ++j) {
            CHECK(mapped16[j] != mapped16[i]);
        }
    }
    (void)mapped;

    /* 3. While pinned: WRITE, TRUNCATE, UNLINK, RENAME (src & dst), UNMOUNT, second SWAP_MAP -> BUSY! */
    CHECK(transfer(MFS_MESSAGE_WRITE, swapf, 0, page, 16U, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_BUSY);
    req = mfs_test_request(MFS_MESSAGE_TRUNCATE, swapf);
    mfs_test_put64(req.payload + 16, 0U);
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_BUSY);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "swapfile") == MFS_RESULT_BUSY);
    {
        char n1[] = "swapfile";
        char n2[] = "other";
        req = mfs_test_request(MFS_MESSAGE_RENAME, root);
        mfs_test_put32(req.payload + 24, root.ino);
        mfs_test_put32(req.payload + 28, root.generation);
        disk.grants[1] = (struct mfs_test_grant){n1, sizeof(n1) - 1, MICROS_GRANT_PERMISSION_READ};
        disk.grants[2] = (struct mfs_test_grant){n2, sizeof(n2) - 1, MICROS_GRANT_PERMISSION_READ};
        mfs_test_put32(req.payload + 16, 1U);
        mfs_test_put32(req.payload + 20, sizeof(n1) - 1);
        mfs_test_put32(req.payload + 32, 2U);
        mfs_test_put32(req.payload + 36, sizeof(n2) - 1);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_BUSY);
        /* Reverse: renaming other -> swapfile (overwriting pinned dest) MUST also return BUSY! */
        mfs_test_put32(req.payload + 16, 2U);
        mfs_test_put32(req.payload + 20, sizeof(n2) - 1);
        mfs_test_put32(req.payload + 32, 1U);
        mfs_test_put32(req.payload + 36, sizeof(n1) - 1);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_BUSY);
    }
    CHECK(simple(MFS_MESSAGE_SWAP_UNPIN, otherf) == MFS_RESULT_STATE);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_BUSY);

    /* 4. Unpin -> test chunked SWAP_MAP (2 chunks of 8 slots: non-final does not pin, final pins!). */
    CHECK(simple(MFS_MESSAGE_SWAP_UNPIN, swapf) == MFS_RESULT_OK);
    CHECK(state.swap_pinned_ino == 0U);
    {
        uint32_t chunk_a[8] = {0};
        uint32_t chunk_b[8] = {0};

        req = mfs_test_request(MFS_MESSAGE_SWAP_MAP, swapf);
        disk.grants[1] = (struct mfs_test_grant){chunk_a, sizeof(chunk_a), MICROS_GRANT_PERMISSION_WRITE};
        mfs_test_put32(req.payload + 16, 8U);
        mfs_test_put32(req.payload + 20, 1U);
        mfs_test_put32(req.payload + 24, 32U);
        mfs_test_put32(req.payload + 28, 0U);
        mfs_test_put32(req.payload + 32, 16U);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        CHECK(state.swap_pinned_ino == 0U);

        req = mfs_test_request(MFS_MESSAGE_SWAP_MAP, swapf);
        disk.grants[1] = (struct mfs_test_grant){chunk_b, sizeof(chunk_b), MICROS_GRANT_PERMISSION_WRITE};
        mfs_test_put32(req.payload + 16, 8U);
        mfs_test_put32(req.payload + 20, 1U);
        mfs_test_put32(req.payload + 24, 32U);
        mfs_test_put32(req.payload + 28, 8U);
        mfs_test_put32(req.payload + 32, 16U);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        CHECK(state.swap_pinned_ino == swapf.ino);
        for (uint32_t i = 0U; i < 8U; ++i) {
            CHECK(chunk_a[i] == mapped16[i]);
            CHECK(chunk_b[i] == mapped16[8U + i]);
        }
        CHECK(simple(MFS_MESSAGE_SWAP_UNPIN, swapf) == MFS_RESULT_OK);
        CHECK(state.swap_pinned_ino == 0U);
    }
    CHECK(transfer(MFS_MESSAGE_WRITE, swapf, 0, page, 16U, MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, otherf) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, swapf) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "swapfile") == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
}

static void test_reopen_and_repin_swap_after_dirty_remount(void)
{
    struct mfs_test_node root;
    struct mfs_test_node file;
    struct mfs_test_node swapf;
    struct micros_ipc_message req;
    uint8_t page[MFS_BLOCK_SIZE];
    uint8_t out[16];
    uint32_t mapped[4];

    memset(&disk, 0, sizeof(disk));
    memset(page, 0x7a, sizeof(page));
    backend = mfs_test_backend(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MKFS, no_node) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);

    uint8_t live_bytes[8] = "M18_LIVE";

    CHECK(name_call(MFS_MESSAGE_CREATE, root, "open.dat") == MFS_RESULT_OK);
    file = mfs_test_reply_node(&reply);
    CHECK(transfer(MFS_MESSAGE_WRITE, file, 0, live_bytes, 8,
                   MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    CHECK(name_call(MFS_MESSAGE_CREATE, root, "swap.bin") == MFS_RESULT_OK);
    swapf = mfs_test_reply_node(&reply);
    for (uint32_t b = 0U; b < 5U; ++b) {
        CHECK(transfer(MFS_MESSAGE_WRITE, swapf, (uint64_t)b * MFS_BLOCK_SIZE,
                       page, sizeof(page), MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
    }
    req = mfs_test_request(MFS_MESSAGE_SWAP_MAP, swapf);
    disk.grants[1] = (struct mfs_test_grant){mapped, sizeof(mapped), MICROS_GRANT_PERMISSION_WRITE};
    mfs_test_put32(req.payload + 16, 4U);
    mfs_test_put32(req.payload + 20, 1U);
    mfs_test_put32(req.payload + 24, sizeof(mapped));
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
    CHECK(state.swap_pinned_ino == swapf.ino);

    /* Simulate sudden MFS crash & RS reincarnation without unmount. */
    mfs_test_reboot(&disk);
    CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(simple(MFS_MESSAGE_MOUNT, no_node) == MFS_RESULT_OK);
    CHECK(state.open_refs[file.ino] == 0U && state.swap_pinned_ino == 0U);

    /* VFS resynchronizes open_refs[] via REOPEN and swap_pinned_ino via REPIN_SWAP. */
    req = mfs_test_request(MFS_MESSAGE_REOPEN, file);
    mfs_test_put32(req.payload + 16, 2U);
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
    CHECK(state.open_refs[file.ino] == 2U);

    req = mfs_test_request(MFS_MESSAGE_REOPEN, swapf);
    mfs_test_put32(req.payload + 16, 1U);
    CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
    CHECK(state.open_refs[swapf.ino] == 1U);

    CHECK(simple(MFS_MESSAGE_REPIN_SWAP, swapf) == MFS_RESULT_OK);
    CHECK(state.swap_pinned_ino == swapf.ino);
    CHECK(name_call(MFS_MESSAGE_UNLINK, root, "swap.bin") == MFS_RESULT_BUSY);

    /* Reading the reopened file directly without a fresh LOOKUP works seamlessly. */
    memset(out, 0, sizeof(out));
    CHECK(transfer(MFS_MESSAGE_READ, file, 0, out, 8, MICROS_GRANT_PERMISSION_WRITE)
          == MFS_RESULT_OK);
    CHECK(memcmp(out, "M18_LIVE", 8) == 0);

    /* Unpin swap and drop reopened refs cleanly -> UNMOUNT succeeds. */
    CHECK(simple(MFS_MESSAGE_SWAP_UNPIN, swapf) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, swapf) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);
    CHECK(simple(MFS_MESSAGE_PUTNODE, file) == MFS_RESULT_OK);

    /* Unlinked-while-open file survives live recovery MOUNT + REOPEN + READ, then reclaims on PUTNODE. */
    {
        struct mfs_test_node orphan;
        uint8_t secret[8] = "ORPHAN42";

        CHECK(name_call(MFS_MESSAGE_CREATE, root, "ghost.tmp") == MFS_RESULT_OK);
        orphan = mfs_test_reply_node(&reply);
        CHECK(transfer(MFS_MESSAGE_WRITE, orphan, 0, secret, 8,
                       MICROS_GRANT_PERMISSION_READ) == MFS_RESULT_OK);
        CHECK(name_call(MFS_MESSAGE_UNLINK, root, "ghost.tmp") == MFS_RESULT_OK);

        mfs_test_reboot(&disk);
        CHECK(mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
        req = mfs_test_request(MFS_MESSAGE_MOUNT, no_node);
        mfs_test_put32(req.payload + 4, MFS_MOUNT_REQ_LIVE_RECOVERY);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        CHECK(mfs_test_get64(&reply.payload[24]) == 0U); /* Orphan preserved! */

        req = mfs_test_request(MFS_MESSAGE_REOPEN, orphan);
        mfs_test_put32(req.payload + 16, 1U);
        CHECK(mfs_test_call(&state, &backend, &req, &reply) == MFS_RESULT_OK);
        memset(out, 0, sizeof(out));
        CHECK(transfer(MFS_MESSAGE_READ, orphan, 0, out, 8, MICROS_GRANT_PERMISSION_WRITE)
              == MFS_RESULT_OK);
        CHECK(memcmp(out, "ORPHAN42", 8) == 0);
        CHECK(simple(MFS_MESSAGE_PUTNODE, orphan) == MFS_RESULT_OK);
        CHECK(simple(MFS_MESSAGE_UNMOUNT, no_node) == MFS_RESULT_OK);
    }
}

int main(void)
{
    test_orphan_recovery_and_sparse_io();
    test_metadata_and_links();
    test_mount_refuses_invalid_ownership();
    test_duplicate_names_across_directory_blocks();
    test_sparse_growth_clears_imported_tail(200);
    test_sparse_growth_clears_imported_tail(2 * MFS_BLOCK_SIZE + 200);
    test_fifo_persistence_and_rejection();
    test_statvfs_live_accounting();
    test_double_indirect_sparse_truncate_and_recovery();
    test_lru_data_block_cache_coherency();
    test_scaled_inodes_and_batched_recovery();
    test_mkfs_and_fsck_mfs_server_interop();
    test_swap_map_and_pin_guards();
    test_reopen_and_repin_swap_after_dirty_remount();
    return EXIT_SUCCESS;
}
