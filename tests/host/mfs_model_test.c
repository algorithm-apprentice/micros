#include "tests/host/mfs_test.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STEPS = 512, FILE_SIZE = 32, MODEL_FILES = 4 };
#define SEED UINT32_C(0x4d465331)

static struct micros_mfs_state state;
static struct mfs_test_disk disk;
static struct mfs_test_disk baseline;
static struct micros_mfs_backend backend;
static struct micros_ipc_message reply;
static struct mfs_test_node root;
static struct mfs_test_node parents[2];
static const struct mfs_test_node no_node;
static unsigned step;
static unsigned operation;
static unsigned object;
static size_t cut;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "seed=%" PRIu32 " step=%u op=%u object=%u cut=%zu line=%d: %s\n", \
                SEED, step, operation, object, cut, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

struct file_model {
    uint8_t data[FILE_SIZE];
    bool left;
    uint32_t size;
};

static uint32_t random_step(uint32_t *seed)
{
    uint32_t value = *seed;

    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    *seed = value;
    return value;
}

static enum micros_mfs_result call(struct micros_ipc_message request)
{
    return mfs_test_call(&state, &backend, &request, &reply);
}

static void mount_volume(void)
{
    CHECK(micros_mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_MOUNT, no_node)) == MICROS_MFS_RESULT_OK);
    root = mfs_test_reply_node(&reply);
}

static enum micros_mfs_result named(uint32_t type, struct mfs_test_node dir, char *name)
{
    struct micros_ipc_message request = mfs_test_request(type, dir);

    disk.grants[1] = (struct mfs_test_grant){name, strlen(name), MICROS_GRANT_PERMISSION_READ};
    mfs_test_put32(request.payload + 16, 1);
    mfs_test_put32(request.payload + 20, (uint32_t)strlen(name));
    return call(request);
}

static void put(struct mfs_test_node node)
{
    CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_PUTNODE, node)) == MICROS_MFS_RESULT_OK);
}

static struct mfs_test_node lookup(struct mfs_test_node dir, char *name)
{
    CHECK(named(MICROS_MFS_MESSAGE_LOOKUP, dir, name) == MICROS_MFS_RESULT_OK);
    return mfs_test_reply_node(&reply);
}

static void lookup_parents(void)
{
    parents[0] = lookup(root, "left");
    parents[1] = lookup(root, "right");
}

static enum micros_mfs_result rename_node(struct mfs_test_node from, struct mfs_test_node to, char *name)
{
    struct micros_ipc_message request = mfs_test_request(MICROS_MFS_MESSAGE_RENAME, from);

    disk.grants[1] = (struct mfs_test_grant){name, strlen(name), MICROS_GRANT_PERMISSION_READ};
    mfs_test_put32(request.payload + 16, 1);
    mfs_test_put32(request.payload + 20, (uint32_t)strlen(name));
    mfs_test_put32(request.payload + 24, to.ino);
    mfs_test_put32(request.payload + 28, to.generation);
    mfs_test_put32(request.payload + 32, 1);
    mfs_test_put32(request.payload + 36, (uint32_t)strlen(name));
    return call(request);
}

static enum micros_mfs_result transfer(uint32_t type, struct mfs_test_node node, uint8_t *data, uint32_t length)
{
    struct micros_ipc_message request = mfs_test_request(type, node);
    uint32_t permission = type == MICROS_MFS_MESSAGE_WRITE
        ? MICROS_GRANT_PERMISSION_READ : MICROS_GRANT_PERMISSION_WRITE;

    disk.grants[1] = (struct mfs_test_grant){data, length, permission};
    mfs_test_put32(request.payload + 24, length);
    mfs_test_put32(request.payload + 28, 1);
    return call(request);
}

static void assert_cut_tree(bool moved)
{
    size_t side = moved ? 1 : 0;
    struct mfs_test_node child = lookup(parents[side], "child");
    struct mfs_test_node parent = lookup(child, "..");

    CHECK(parent.ino == parents[side].ino);
    CHECK(named(MICROS_MFS_MESSAGE_LOOKUP, parents[1 - side], "child") == MICROS_MFS_RESULT_NOT_FOUND);
}

static void test_replay_of_cached_header(void)
{
    const uint32_t journal = MFS_TEST_BLOCKS - MICROS_MFS_JOURNAL_BLOCKS;

    /* First cut happens on a retry against the still-live BLK cache. A home
       write can reach disk immediately, while the failed FUA is only cached. */
    disk.failed_fua_block = journal;
    CHECK(rename_node(parents[0], parents[1], "child") == MICROS_MFS_RESULT_IO);
    CHECK(memcmp(disk.live[journal], disk.stable[journal], MICROS_MFS_BLOCK_SIZE) != 0);
    CHECK(micros_mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    disk.writes_until_cut = 1;
    CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_MOUNT, no_node)) == MICROS_MFS_RESULT_IO);
    mfs_test_reboot(&disk);
    mount_volume();
    lookup_parents();
    assert_cut_tree(true);
}

static void test_repair_after_cached_header_clear(void)
{
    const uint32_t journal = MFS_TEST_BLOCKS - MICROS_MFS_JOURNAL_BLOCKS;
    const uint8_t empty_header[MICROS_MFS_BLOCK_SIZE] = {0};
    uint8_t data[] = {42};
    struct mfs_test_node orphan;

    CHECK(named(MICROS_MFS_MESSAGE_CREATE, root, "orphan") == MICROS_MFS_RESULT_OK);
    orphan = mfs_test_reply_node(&reply);
    CHECK(transfer(MICROS_MFS_MESSAGE_WRITE, orphan, data, sizeof(data)) == MICROS_MFS_RESULT_OK);

    /* The unlink commits; only its final header clear fails, after BLK
       cached the empty header. Keep the inode referenced for mount repair. */
    disk.failed_fua_block = journal;
    disk.fua_writes_to_skip = 1;
    CHECK(named(MICROS_MFS_MESSAGE_UNLINK, root, "orphan") == MICROS_MFS_RESULT_IO);
    CHECK(memcmp(disk.live[journal], empty_header, sizeof(empty_header)) == 0);
    CHECK(memcmp(disk.stable[journal], empty_header, sizeof(empty_header)) != 0);

    /* Restart MFS against the same cache and allow only one persistence step.
       A journal image write here would invalidate the still-durable header. */
    CHECK(micros_mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    disk.writes_until_cut = 1;
    CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_MOUNT, no_node)) == MICROS_MFS_RESULT_IO);
    mfs_test_reboot(&disk);
    CHECK(memcmp(disk.stable[journal], empty_header, sizeof(empty_header)) == 0);
    mount_volume();
    CHECK(mfs_test_get64(reply.payload + 24) == 1);
    CHECK(mfs_test_get64(reply.payload + 32) == 1);
    CHECK(named(MICROS_MFS_MESSAGE_LOOKUP, root, "orphan") == MICROS_MFS_RESULT_NOT_FOUND);
    lookup_parents();
    assert_cut_tree(true);
}

static void test_rename_cutpoints(void)
{
    bool saw_before = false;
    bool saw_after = false;

    CHECK(named(MICROS_MFS_MESSAGE_MKDIR, parents[0], "child") == MICROS_MFS_RESULT_OK);
    struct mfs_test_node child = mfs_test_reply_node(&reply);
    CHECK(named(MICROS_MFS_MESSAGE_MKDIR, child, "nested") == MICROS_MFS_RESULT_OK);
    CHECK(rename_node(parents[0], mfs_test_reply_node(&reply), "child") == MICROS_MFS_RESULT_INVALID_OP);
    CHECK(named(MICROS_MFS_MESSAGE_RMDIR, parents[0], "child") == MICROS_MFS_RESULT_NOT_EMPTY);
    baseline = disk;
    for (cut = 0; cut < 20; ++cut) {
        enum micros_mfs_result result;

        disk = baseline;
        mfs_test_reboot(&disk);
        mount_volume();
        lookup_parents();
        disk.writes_until_cut = cut;
        result = rename_node(parents[0], parents[1], "child");
        CHECK(result == MICROS_MFS_RESULT_OK || result == MICROS_MFS_RESULT_IO);
        if (result == MICROS_MFS_RESULT_IO) {
            CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_UNMOUNT, no_node)) == MICROS_MFS_RESULT_IO);
        }
        mfs_test_reboot(&disk);
        mount_volume();
        lookup_parents();
        bool moved = named(MICROS_MFS_MESSAGE_LOOKUP, parents[1], "child") == MICROS_MFS_RESULT_OK;

        assert_cut_tree(moved);
        CHECK(result != MICROS_MFS_RESULT_OK || moved);
        saw_before |= !moved;
        saw_after |= moved && result == MICROS_MFS_RESULT_IO;
    }
    CHECK(saw_before && saw_after);
    disk = baseline;
    mfs_test_reboot(&disk);
    mount_volume();
    lookup_parents();
    test_replay_of_cached_header();
}

static void check_files(const struct file_model *files, char names[MODEL_FILES][3])
{
    for (size_t i = 0; i < MODEL_FILES; ++i) {
        const struct file_model *file = &files[i];
        size_t side = file->left ? 0 : 1;
        uint8_t actual[FILE_SIZE];
        struct mfs_test_node node = lookup(parents[side], names[i]);

        CHECK(named(MICROS_MFS_MESSAGE_LOOKUP, parents[1 - side], names[i]) == MICROS_MFS_RESULT_NOT_FOUND);
        CHECK(transfer(MICROS_MFS_MESSAGE_READ, node, actual, FILE_SIZE) == MICROS_MFS_RESULT_OK);
        CHECK(mfs_test_get32(reply.payload + 12) == file->size);
        CHECK(memcmp(actual, file->data, file->size) == 0);
        put(node);
    }
}

static void mixed_model(void)
{
    struct file_model files[MODEL_FILES] = {0};
    char names[MODEL_FILES][3] = {"f0", "f1", "f2", "f3"};
    uint32_t seed = SEED;

    for (size_t i = 0; i < MODEL_FILES; ++i) {
        CHECK(named(MICROS_MFS_MESSAGE_CREATE, parents[0], names[i]) == MICROS_MFS_RESULT_OK);
        files[i].left = true;
        put(mfs_test_reply_node(&reply));
    }
    for (step = 0; step < STEPS; ++step) {
        operation = random_step(&seed) % 4;
        object = random_step(&seed) % MODEL_FILES;
        struct file_model *file = &files[object];
        size_t side = file->left ? 0 : 1;
        struct mfs_test_node node = lookup(parents[side], names[object]);

        if (operation == 0) {
            for (size_t i = 0; i < FILE_SIZE; ++i) {
                file->data[i] = (uint8_t)random_step(&seed);
            }
            file->size = FILE_SIZE;
            CHECK(transfer(MICROS_MFS_MESSAGE_WRITE, node, file->data, FILE_SIZE) == MICROS_MFS_RESULT_OK);
        } else if (operation == 1) {
            uint32_t size = random_step(&seed) % (FILE_SIZE + 1);
            struct micros_ipc_message request = mfs_test_request(MICROS_MFS_MESSAGE_TRUNCATE, node);

            mfs_test_put64(request.payload + 16, size);
            CHECK(call(request) == MICROS_MFS_RESULT_OK);
            memset(file->data + size, 0, FILE_SIZE - size);
            file->size = size;
        } else if (operation == 2) {
            CHECK(rename_node(parents[side], parents[1 - side], names[object]) == MICROS_MFS_RESULT_OK);
            file->left = !file->left;
        } else {
            mfs_test_reboot(&disk);
            mount_volume();
            lookup_parents();
            check_files(files, names);
            continue;
        }
        put(node);
        check_files(files, names);
    }
}

int main(void)
{
    backend = mfs_test_backend(&disk);
    disk.write_through = true; /* A cache may evict home writes before the final flush. */
    CHECK(micros_mfs_state_initialize(&state, MFS_TEST_BLOCKS, MFS_TEST_CLIENT));
    CHECK(call(mfs_test_request(MICROS_MFS_MESSAGE_MKFS, no_node)) == MICROS_MFS_RESULT_OK);
    mount_volume();
    CHECK(named(MICROS_MFS_MESSAGE_MKDIR, root, "left") == MICROS_MFS_RESULT_OK);
    put(mfs_test_reply_node(&reply));
    CHECK(named(MICROS_MFS_MESSAGE_MKDIR, root, "right") == MICROS_MFS_RESULT_OK);
    put(mfs_test_reply_node(&reply));
    lookup_parents();
    test_rename_cutpoints();
    test_repair_after_cached_header_clear();
    mixed_model();
    return EXIT_SUCCESS;
}
