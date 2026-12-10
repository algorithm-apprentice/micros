#include "tests/host/ramfs_test_internal.h"

#include <string.h>

struct ramfs_creation_case {
    struct micros_ramfs_reply_action action;
    struct micros_ipc_message message;
    uint8_t malformed_name[4];
    uint64_t root;
    uint64_t created;
    size_t index;
};

struct ramfs_lookup_case {
    struct micros_ramfs_reply_action action;
    struct micros_ipc_message message;
    uint8_t overlong[MICROS_RAMFS_NAME_MAX + 2];
    uint8_t embedded[6];
    uint8_t missing_nul[4];
    uint8_t missing_then_overlong[sizeof("/missing/") + MICROS_RAMFS_NAME_MAX + 1];
    uint64_t root;
    uint64_t etc;
    uint64_t motd;
};

static const uint8_t absolute_motd[] = "/etc/motd";
static const uint8_t relative_motd[] = "etc//./motd";
static const uint8_t empty[] = "";
static const uint8_t parent_path[] = "../etc/motd";
static const uint8_t confined_parent[] = "../motd";
static const uint8_t trailing[] = "/etc/motd/";
static const uint8_t missing[] = "/missing";
static const uint8_t dot[] = ".";
static const uint8_t dotdot[] = "..";
static const uint8_t parent_name[] = "../name";

static bool lookup_absolute_relative_references(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
EXPECT_TRUE(ramfs_test_initialize_mounted(fixture));
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            absolute_motd,
            sizeof(absolute_motd),
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[16]) == work->motd);
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[24]) == 13);
    EXPECT_TRUE(fixture->state.nodes[2].reference_count == 1);

    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            relative_motd,
            sizeof(relative_motd),
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(fixture->state.nodes[2].reference_count == 2);
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            empty,
            sizeof(empty),
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[16]) == work->root);
    EXPECT_TRUE(fixture->state.nodes[0].reference_count == 2);
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            parent_path,
            sizeof(parent_path),
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    return true;
}

static bool lookup_confined_root(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            (const uint8_t *)"/etc",
            5,
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[16]) == work->etc);
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->etc,
            work->etc,
            confined_parent,
            sizeof(confined_parent),
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[16]) == work->motd);

    ramfs_test_reset_bus(fixture);
    work->message = ramfs_test_lookup_request(work->root, work->etc, 1, 0);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    EXPECT_TRUE(fixture->bus.calls == 0);
    return true;
}

static bool lookup_trailing_missing_bounds(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            trailing,
            sizeof(trailing),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            missing,
            sizeof(missing),
            MICROS_RAMFS_RESULT_NOT_FOUND,
            &work->action
        )
    );
    memcpy(work->missing_then_overlong, "/missing/", sizeof("/missing/") - 1);
    memset(
        &work->missing_then_overlong[sizeof("/missing/") - 1],
        'a',
        MICROS_RAMFS_NAME_MAX + 1
    );
    work->missing_then_overlong[sizeof(work->missing_then_overlong) - 1] = 0;
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            work->missing_then_overlong,
            sizeof(work->missing_then_overlong),
            MICROS_RAMFS_RESULT_NOT_FOUND,
            &work->action
        )
    );
    {
        uint8_t file_then_overlong[sizeof("/etc/motd/") - 1 + MICROS_RAMFS_NAME_MAX + 2];

        memcpy(file_then_overlong, "/etc/motd/", sizeof("/etc/motd/") - 1);
        memset(
            &file_then_overlong[sizeof("/etc/motd/") - 1],
            'b',
            MICROS_RAMFS_NAME_MAX + 1
        );
        file_then_overlong[sizeof(file_then_overlong) - 1] = 0;
        EXPECT_TRUE(
            ramfs_test_lookup_path(
                fixture,
                work->root,
                work->root,
                file_then_overlong,
                sizeof(file_then_overlong),
                MICROS_RAMFS_RESULT_NOT_DIRECTORY,
                &work->action
            )
        );
    }

    memset(work->overlong, 'a', sizeof(work->overlong));
    work->overlong[sizeof(work->overlong) - 1] = 0;
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            work->overlong,
            sizeof(work->overlong),
            MICROS_RAMFS_RESULT_RANGE,
            &work->action
        )
    );
    return true;
}

static bool lookup_non_directory_starts(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->root,
            empty,
            sizeof(empty),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->root,
            dot,
            sizeof(dot),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->root,
            dotdot,
            sizeof(dotdot),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->root,
            parent_name,
            sizeof(parent_name),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->root,
            (const uint8_t *)"/etc",
            5,
            MICROS_RAMFS_RESULT_OK,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->motd,
            work->motd,
            dot,
            sizeof(dot),
            MICROS_RAMFS_RESULT_NOT_DIRECTORY,
            &work->action
        )
    );
    return true;
}

static bool lookup_malformed_and_ranges(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            work->embedded,
            sizeof(work->embedded),
            MICROS_RAMFS_RESULT_MALFORMED,
            &work->action
        )
    );
    EXPECT_TRUE(
        ramfs_test_lookup_path(
            fixture,
            work->root,
            work->root,
            work->missing_nul,
            sizeof(work->missing_nul),
            MICROS_RAMFS_RESULT_MALFORMED,
            &work->action
        )
    );

    ramfs_test_reset_bus(fixture);
    work->message = ramfs_test_lookup_request(work->root, work->root, 0, 0);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    work->message = ramfs_test_lookup_request(
        work->root,
        work->root,
        MICROS_RAMFS_PATH_MAX + 1,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    work->message = ramfs_test_lookup_request(work->root, work->root, 1, UINT64_MAX);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    return true;
}

static bool lookup_grant_and_reference_overflow(
    struct ramfs_test_fixture *fixture,
    struct ramfs_lookup_case *work
)
{
    ramfs_test_reset_bus(fixture);
    fixture->bus.storage[0] = 0;
    fixture->bus.reject = true;
    work->message = ramfs_test_lookup_request(work->root, work->root, 1, 0);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_GRANT
        )
    );

    fixture->state.nodes[2].reference_count = UINT32_MAX;
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, absolute_motd, sizeof(absolute_motd));
    work->message = ramfs_test_lookup_request(
        work->root,
        work->root,
        sizeof(absolute_motd),
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_NO_SPACE
        )
    );
    return true;
}

static bool creation_file_and_duplicate(
    struct ramfs_test_fixture *fixture,
    struct ramfs_creation_case *work
)
{
EXPECT_TRUE(ramfs_test_initialize_mounted(fixture));
    EXPECT_TRUE(
        ramfs_test_create_node(
            fixture,
            MICROS_RAMFS_MESSAGE_CREATE,
            work->root,
            MICROS_RAMFS_MODE_REGULAR | UINT32_C(0640),
            "file",
            &work->action
        )
    );
    work->created = ramfs_test_read_u64_le(&work->action.message.payload[16]);
    EXPECT_TRUE(work->created == micros_ramfs_handle(3, 1));
    EXPECT_TRUE(fixture->state.nodes[3].reference_count == 1);
    EXPECT_TRUE(fixture->state.nodes[3].link_count == 1);
    EXPECT_TRUE(
        ramfs_test_read_u32_le(&work->action.message.payload[44])
            == (MICROS_RAMFS_MODE_REGULAR | UINT32_C(0640))
    );

    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "file", 5);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        5,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_EXISTS
        )
    );
    return true;
}

static bool creation_mkdir_and_parent_authority(
    struct ramfs_test_fixture *fixture,
    struct ramfs_creation_case *work
)
{
    EXPECT_TRUE(
        ramfs_test_create_node(
            fixture,
            MICROS_RAMFS_MESSAGE_MKDIR,
            work->root,
            MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0750),
            "dir",
            &work->action
        )
    );
    EXPECT_TRUE(ramfs_test_read_u64_le(&work->action.message.payload[16]) == 0);
    EXPECT_TRUE(fixture->state.nodes[4].reference_count == 0);
    EXPECT_TRUE(fixture->state.nodes[4].link_count == 2);
    EXPECT_TRUE(fixture->state.nodes[0].link_count == 4);

    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "child", 6);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->created,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        6,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_NOT_DIRECTORY
        )
    );
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        micros_ramfs_handle(1, 1),
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        6,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_REFERENCE
        )
    );
    return true;
}

static bool creation_mode_and_range_rejections(
    struct ramfs_test_fixture *fixture,
    struct ramfs_creation_case *work
)
{
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755),
        2,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_MALFORMED
        )
    );
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_MKDIR,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        2,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_MALFORMED
        )
    );

    ramfs_test_reset_bus(fixture);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        1,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        MICROS_RAMFS_NAME_MAX + 2,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );
    return true;
}

static bool creation_name_and_copy_rejections(
    struct ramfs_test_fixture *fixture,
    struct ramfs_creation_case *work
)
{
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, work->malformed_name, sizeof(work->malformed_name));
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        sizeof(work->malformed_name),
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_MALFORMED
        )
    );
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "bad/name", 9);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        9,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_MALFORMED
        )
    );
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, ".\0", 2);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        2,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_EXISTS
        )
    );
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "..\0", 3);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        3,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_EXISTS
        )
    );
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "x\0", 2);
    fixture->bus.reject = true;
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        2,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_GRANT
        )
    );
    return true;
}

static bool creation_node_capacity(
    struct ramfs_test_fixture *fixture,
    struct ramfs_creation_case *work
)
{
    EXPECT_TRUE(ramfs_test_initialize_mounted(fixture));
    for (work->index = 0; work->index < 61; ++work->index) {
        char name[4];

        name[0] = 'd';
        name[1] = (char)('0' + (work->index / 10) % 10);
        name[2] = (char)('0' + work->index % 10);
        name[3] = '\0';
        EXPECT_TRUE(
            ramfs_test_create_node(
                fixture,
                MICROS_RAMFS_MESSAGE_MKDIR,
                work->root,
                MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755),
                name,
                &work->action
            )
        );
    }
    EXPECT_TRUE(fixture->state.node_count == MICROS_RAMFS_NODE_CAPACITY);
    EXPECT_TRUE(fixture->state.nodes[0].link_count == 64);
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "etc\0", 4);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        4,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_EXISTS
        )
    );
    EXPECT_TRUE(fixture->bus.calls == 1);
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "full\0", 5);
    work->message = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE,
        work->root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        5,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &work->message,
            MICROS_RAMFS_RESULT_NO_SPACE
        )
    );
    EXPECT_TRUE(fixture->bus.calls == 1);
    return true;
}

bool ramfs_test_lookup_semantics_and_reference_limits_are_exact(
    struct ramfs_test_fixture *fixture
)
{
    struct ramfs_lookup_case work;
    work.embedded[0] = '/';
    work.embedded[1] = 'e';
    work.embedded[2] = 't';
    work.embedded[3] = '\0';
    work.embedded[4] = 'c';
    work.embedded[5] = '\0';
    work.missing_nul[0] = '/';
    work.missing_nul[1] = 'e';
    work.missing_nul[2] = 't';
    work.missing_nul[3] = 'c';
    work.root = micros_ramfs_handle(0, 1);
    work.etc = micros_ramfs_handle(1, 1);
    work.motd = micros_ramfs_handle(2, 1);

    return lookup_absolute_relative_references(fixture, &work)
        && lookup_confined_root(fixture, &work)
        && lookup_trailing_missing_bounds(fixture, &work)
        && lookup_non_directory_starts(fixture, &work)
        && lookup_malformed_and_ranges(fixture, &work)
        && lookup_grant_and_reference_overflow(fixture, &work);
}

static struct micros_ipc_message ramfs_test_unlink_request(
    uint32_t type,
    uint64_t parent,
    uint32_t length
)
{
    struct micros_ipc_message message = ramfs_test_request(type);

    ramfs_test_write_u64_le(&message.payload[8], parent);
    ramfs_test_write_u32_le(&message.payload[16], 1);
    ramfs_test_write_u32_le(&message.payload[20], length);
    ramfs_test_write_u64_le(&message.payload[24], 0);
    return message;
}

static struct micros_ipc_message ramfs_test_rename_request(
    uint64_t old_parent,
    uint64_t new_parent,
    uint32_t old_length,
    uint32_t new_length
)
{
    struct micros_ipc_message message = ramfs_test_request(MICROS_RAMFS_MESSAGE_RENAME);

    ramfs_test_write_u64_le(&message.payload[8], old_parent);
    ramfs_test_write_u64_le(&message.payload[16], new_parent);
    ramfs_test_write_u32_le(&message.payload[24], 1);
    ramfs_test_write_u32_le(&message.payload[28], old_length);
    ramfs_test_write_u64_le(&message.payload[32], 0);
    ramfs_test_write_u32_le(&message.payload[40], new_length);
    return message;
}

static struct micros_ipc_message ramfs_test_truncate_request(
    uint64_t node,
    uint64_t new_size
)
{
    struct micros_ipc_message message = ramfs_test_request(MICROS_RAMFS_MESSAGE_TRUNCATE);

    ramfs_test_write_u64_le(&message.payload[8], node);
    ramfs_test_write_u64_le(&message.payload[16], new_size);
    return message;
}

static bool mutations_truncate_fifo_and_unlink_while_open(
    struct ramfs_test_fixture *fixture
)
{
    struct micros_ramfs_reply_action action;
    struct micros_ipc_message msg;
    uint64_t root = micros_ramfs_handle(0, 1);
    uint64_t file_h;
    uint64_t fifo_h;
    uint64_t dir_a;
    uint64_t dir_b;
    uint64_t sub;
    uint16_t baseline_nodes;
    uint16_t baseline_blocks;

    EXPECT_TRUE(ramfs_test_initialize_mounted(fixture));
    baseline_nodes = fixture->state.node_count;
    baseline_blocks = fixture->state.allocated_block_count;

    /* 1. Create regular file, write 2 blocks, truncate shrink & sparse extend. */
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_CREATE, root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644), "tmp", &action
    ));
    file_h = ramfs_test_read_u64_le(&action.message.payload[16]);
    ramfs_test_reset_bus(fixture);
    memset(fixture->bus.storage, 'A', MICROS_RAMFS_BLOCK_SIZE);
    msg = ramfs_test_request(MICROS_RAMFS_MESSAGE_WRITE);
    ramfs_test_write_u64_le(&msg.payload[8], file_h);
    ramfs_test_write_u64_le(&msg.payload[16], 0);
    ramfs_test_write_u32_le(&msg.payload[24], 1);
    ramfs_test_write_u32_le(&msg.payload[28], MICROS_RAMFS_BLOCK_SIZE);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_write_u64_le(&msg.payload[16], MICROS_RAMFS_BLOCK_SIZE);
    ramfs_test_write_u32_le(&msg.payload[28], 16);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    EXPECT_TRUE(fixture->state.allocated_block_count == baseline_blocks + 2);

    /* Shrink to 10 bytes: drops 2nd block and zeroes tail of 1st block. */
    msg = ramfs_test_truncate_request(file_h, 10);
    EXPECT_TRUE(
        ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
        && ramfs_test_read_u64_le(&action.message.payload[24]) == 10
        && fixture->state.allocated_block_count == baseline_blocks + 1
    );
    /* Extend sparsely to 20 bytes and verify bytes [10..19] read as zero. */
    msg = ramfs_test_truncate_request(file_h, 20);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memset(fixture->bus.storage, 0xff, 20);
    msg = ramfs_test_request(MICROS_RAMFS_MESSAGE_READ);
    ramfs_test_write_u64_le(&msg.payload[8], file_h);
    ramfs_test_write_u64_le(&msg.payload[16], 0);
    ramfs_test_write_u32_le(&msg.payload[24], 1);
    ramfs_test_write_u32_le(&msg.payload[28], 20);
    EXPECT_TRUE(
        ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
        && memcmp(fixture->bus.storage, "AAAAAAAAAA", 10) == 0
        && memcmp(fixture->bus.storage + 10, "\0\0\0\0\0\0\0\0\0\0", 10) == 0
    );

    /* 2. Unlink while open: path disappears, open handle still readable, PUTNODE reclaims! */
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "tmp", 4);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, root, 4);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NOT_DIRECTORY));
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 4);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/tmp", 5);
    msg = ramfs_test_lookup_request(root, root, 5, 0);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NOT_FOUND));
    /* Open handle still readable while detached. */
    ramfs_test_reset_bus(fixture);
    msg = ramfs_test_request(MICROS_RAMFS_MESSAGE_READ);
    ramfs_test_write_u64_le(&msg.payload[8], file_h);
    ramfs_test_write_u32_le(&msg.payload[24], 1);
    ramfs_test_write_u32_le(&msg.payload[28], 4);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    /* Final PUTNODE reclaims node & block; re-creating bumps generation so stale handle fails! */
    msg = ramfs_test_putnode_request(file_h, 1);
    EXPECT_TRUE(
        ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
        && fixture->state.node_count == baseline_nodes
        && fixture->state.allocated_block_count == baseline_blocks
    );
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_CREATE, root,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644), "reused", &action
    ));
    EXPECT_TRUE(ramfs_test_read_u64_le(&action.message.payload[16]) == micros_ramfs_handle(3, 2));
    msg = ramfs_test_truncate_request(file_h, 0);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NODE));
    msg = ramfs_test_putnode_request(micros_ramfs_handle(3, 2), 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "reused", 7);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 7);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));

    /* 3. MKFIFO: lookup sees FIFO mode; read/write/truncate rejected; unlink reclaims. */
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_MKFIFO, root,
        MICROS_RAMFS_MODE_FIFO | UINT32_C(0640), "pipe0", &action
    ));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/pipe0", 7);
    msg = ramfs_test_lookup_request(root, root, 7, 0);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    fifo_h = ramfs_test_read_u64_le(&action.message.payload[16]);
    EXPECT_TRUE(
        ramfs_test_read_u32_le(&action.message.payload[44])
            == (MICROS_RAMFS_MODE_FIFO | UINT32_C(0640))
    );
    msg = ramfs_test_truncate_request(fifo_h, 0);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_STATE));
    msg = ramfs_test_putnode_request(fifo_h, 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "pipe0", 6);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 6);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));

    /* 3b. MKSOCK: lookup sees SOCKET mode; read/write/truncate rejected; unlink reclaims. */
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_MKSOCK, root,
        MICROS_RAMFS_MODE_SOCKET | UINT32_C(0750), "sock0", &action
    ));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/sock0", 7);
    msg = ramfs_test_lookup_request(root, root, 7, 0);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    fifo_h = ramfs_test_read_u64_le(&action.message.payload[16]);
    EXPECT_TRUE(
        ramfs_test_read_u32_le(&action.message.payload[44])
            == (MICROS_RAMFS_MODE_SOCKET | UINT32_C(0750))
    );
    msg = ramfs_test_truncate_request(fifo_h, 0);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_STATE));
    msg = ramfs_test_putnode_request(fifo_h, 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "sock0", 6);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 6);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));

    /* 4. Directory rename, cycle rejection, non-empty rmdir rejection, clean teardown. */
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_MKDIR, root,
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), "da", &action
    ));
    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_MKDIR, root,
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), "db", &action
    ));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/da", 4);
    msg = ramfs_test_lookup_request(root, root, 4, 0);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    dir_a = ramfs_test_read_u64_le(&action.message.payload[16]);
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/db", 4);
    msg = ramfs_test_lookup_request(root, root, 4, 0);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    dir_b = ramfs_test_read_u64_le(&action.message.payload[16]);

    EXPECT_TRUE(ramfs_test_create_node(
        fixture, MICROS_RAMFS_MESSAGE_MKDIR, dir_a,
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), "sub", &action
    ));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "/da/sub", 8);
    msg = ramfs_test_lookup_request(root, root, 8, 0);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    sub = ramfs_test_read_u64_le(&action.message.payload[16]);

    /* Non-empty rmdir fails with NOT_EMPTY; moving da inside da/sub fails with RANGE. */
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "da", 3);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, root, 3);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NOT_EMPTY));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "da\0bad", 7);
    msg = ramfs_test_rename_request(root, sub, 3, 4);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_RANGE));

    /* Move da/sub -> db/moved (child slot > parent slot and across dirs), then rmdir while referenced. */
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "sub\0moved", 10);
    msg = ramfs_test_rename_request(dir_a, dir_b, 4, 6);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "moved", 6);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, dir_b, 6);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    /* Lookup of ".." from an unlinked open directory must return NOT_FOUND, never root. */
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "..", 3);
    msg = ramfs_test_lookup_request(sub, root, 3, 0);
    EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NOT_FOUND));
    msg = ramfs_test_putnode_request(sub, 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    msg = ramfs_test_putnode_request(dir_a, 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    msg = ramfs_test_putnode_request(dir_b, 1);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "da", 3);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, root, 3);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "db", 3);
    msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, root, 3);
    EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));

    /* 5. CREATE with uid/gid + SETATTR (mode with SUID/SGID/ISVTX, uid, gid) + malformed check. */
    ramfs_test_reset_bus(fixture);
    memcpy(fixture->bus.storage, "cred", 5);
    msg = ramfs_test_create_request(
        MICROS_RAMFS_MESSAGE_CREATE, root, MICROS_RAMFS_MODE_REGULAR | UINT32_C(0640), 5, 0
    );
    ramfs_test_write_u32_le(&msg.payload[36], 1000);
    ramfs_test_write_u32_le(&msg.payload[40], 2000);
    EXPECT_TRUE(
        ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
        && ramfs_test_read_u64_le(&action.message.payload[32])
            == (UINT64_C(1000) | (UINT64_C(2000) << 32))
    );
    {
        uint64_t cred_h = ramfs_test_read_u64_le(&action.message.payload[16]);

        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_SETATTR;
        msg.reply_token = 555;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], cred_h);
        ramfs_test_write_u32_le(
            &msg.payload[16],
            MICROS_RAMFS_SETATTR_MODE | MICROS_RAMFS_SETATTR_UID | MICROS_RAMFS_SETATTR_GID
        );
        ramfs_test_write_u32_le(&msg.payload[20], UINT32_C(04755));
        ramfs_test_write_u32_le(&msg.payload[24], 500);
        ramfs_test_write_u32_le(&msg.payload[28], 600);
        EXPECT_TRUE(
            ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
            && ramfs_test_read_u32_le(&action.message.payload[44])
                == (MICROS_RAMFS_MODE_REGULAR | UINT32_C(04755))
            && ramfs_test_read_u64_le(&action.message.payload[32])
                == (UINT64_C(500) | (UINT64_C(600) << 32))
        );
        /* SETATTR timestamps (ATIME + MTIME + CTIME) + STAT metadata query + conflict/zero checks. */
        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_SETATTR;
        msg.reply_token = 556;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], cred_h);
        ramfs_test_write_u32_le(
            &msg.payload[16],
            MICROS_RAMFS_SETATTR_ATIME | MICROS_RAMFS_SETATTR_MTIME | MICROS_RAMFS_SETATTR_CTIME
        );
        ramfs_test_write_u64_le(&msg.payload[24], UINT64_C(1700000001500000000));
        ramfs_test_write_u64_le(&msg.payload[32], UINT64_C(1000));
        ramfs_test_write_u64_le(&msg.payload[40], UINT64_C(1900000002000000456));
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
        /* Combining CTIME with MODE/UID/GID is rejected as MALFORMED. */
        ramfs_test_write_u32_le(
            &msg.payload[16], MICROS_RAMFS_SETATTR_CTIME | MICROS_RAMFS_SETATTR_UID
        );
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_MALFORMED)
        );
        /* Clearing MTIME bit while leaving non-zero mtime_ns is rejected as MALFORMED. */
        ramfs_test_write_u32_le(
            &msg.payload[16], MICROS_RAMFS_SETATTR_ATIME | MICROS_RAMFS_SETATTR_CTIME
        );
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_MALFORMED)
        );
        /* MICROS_RAMFS_MESSAGE_STAT returns exact stored atime/mtime/ctime (no max() heuristic). */
        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_STAT;
        msg.reply_token = 557;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], cred_h);
        EXPECT_TRUE(
            ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
            && ramfs_test_read_u64_le(&action.message.payload[16]) == UINT64_C(1000)
            && ramfs_test_read_u64_le(&action.message.payload[24]) == UINT64_C(1900000002000000456)
            && ramfs_test_read_u64_le(&action.message.payload[32]) == UINT64_C(1700000001500000000)
            && ramfs_test_read_u32_le(&action.message.payload[40]) == 1U
            && ramfs_test_read_u32_le(&action.message.payload[44])
                == (MICROS_RAMFS_MODE_REGULAR | UINT32_C(04755))
        );
        /* Invalid mode bit outside 0x0fff rejected. */
        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_SETATTR;
        msg.reply_token = 558;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], cred_h);
        ramfs_test_write_u32_le(&msg.payload[16], MICROS_RAMFS_SETATTR_MODE);
        ramfs_test_write_u32_le(&msg.payload[20], UINT32_C(0x1000));
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_MALFORMED)
        );
        msg = ramfs_test_putnode_request(cred_h, 1);
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
        ramfs_test_reset_bus(fixture);
        memcpy(fixture->bus.storage, "cred", 5);
        msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 5);
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    }

    /* 6. SYMLINK + READLINK (full & truncated) + LOOKUP (leaf, intermediate, trailing slash) + UNLINK. */
    {
        static const uint8_t sym_payload[] = "slink\0/etc/motd";
        static const uint8_t sym_path[] = "/slink";
        static const uint8_t sym_slash[] = "/slink/";
        static const uint8_t sym_child[] = "/slink/child";
        uint64_t sym_h;

        ramfs_test_reset_bus(fixture);
        memcpy(fixture->bus.storage, sym_payload, sizeof(sym_payload) - 1);
        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_SYMLINK;
        msg.reply_token = 560;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], root);
        ramfs_test_write_u32_le(&msg.payload[16], 9); /* target length "/etc/motd" */
        ramfs_test_write_u32_le(&msg.payload[20], 1); /* grant */
        ramfs_test_write_u64_le(&msg.payload[24], 0); /* grant_offset */
        ramfs_test_write_u32_le(&msg.payload[32], 6); /* name length "slink\0" */
        ramfs_test_write_u32_le(&msg.payload[36], 1000);
        ramfs_test_write_u32_le(&msg.payload[40], 2000);
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
        /* Duplicate symlink name returns EXISTS without mutating state. */
        EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_EXISTS));
        /* Direct leaf lookup succeeds and returns SYMLINK mode + size + uid/gid. */
        EXPECT_TRUE(
            ramfs_test_lookup_path(fixture, root, root, sym_path, sizeof(sym_path),
                                   MICROS_RAMFS_RESULT_OK, &action)
            && ramfs_test_read_u32_le(&action.message.payload[44])
                == (MICROS_RAMFS_MODE_SYMLINK | UINT32_C(0777))
            && ramfs_test_read_u64_le(&action.message.payload[24]) == 9
            && ramfs_test_read_u64_le(&action.message.payload[32])
                == (UINT64_C(1000) | (UINT64_C(2000) << 32))
        );
        sym_h = ramfs_test_read_u64_le(&action.message.payload[16]);
        /* Intermediate and trailing-slash lookup returns MICROS_RAMFS_RESULT_SYMLINK. */
        EXPECT_TRUE(ramfs_test_lookup_path(
            fixture, root, root, sym_slash, sizeof(sym_slash), MICROS_RAMFS_RESULT_SYMLINK, &action));
        EXPECT_TRUE(ramfs_test_lookup_path(
            fixture, root, root, sym_child, sizeof(sym_child), MICROS_RAMFS_RESULT_SYMLINK, &action));
        {
            uint8_t sym_overlong[sizeof("/slink/") - 1 + MICROS_RAMFS_NAME_MAX + 2];

            memcpy(sym_overlong, "/slink/", sizeof("/slink/") - 1);
            memset(
                &sym_overlong[sizeof("/slink/") - 1],
                'c',
                MICROS_RAMFS_NAME_MAX + 1
            );
            sym_overlong[sizeof(sym_overlong) - 1] = 0;
            EXPECT_TRUE(ramfs_test_lookup_path(
                fixture, root, root, sym_overlong, sizeof(sym_overlong),
                MICROS_RAMFS_RESULT_SYMLINK, &action
            ));
        }
        /* Full READLINK and truncated READLINK. */
        ramfs_test_reset_bus(fixture);
        memset(&msg, 0, sizeof(msg));
        msg.source = fixture->state.vfs_endpoint;
        msg.type = MICROS_RAMFS_MESSAGE_READLINK;
        msg.reply_token = 561;
        ramfs_test_write_u32_le(&msg.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
        ramfs_test_write_u64_le(&msg.payload[8], sym_h);
        ramfs_test_write_u64_le(&msg.payload[16], 0);
        ramfs_test_write_u32_le(&msg.payload[24], 1);
        ramfs_test_write_u32_le(&msg.payload[28], 32);
        EXPECT_TRUE(
            ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
            && ramfs_test_read_u32_le(&action.message.payload[40]) == 9
            && memcmp(fixture->bus.storage, "/etc/motd", 9) == 0
        );
        ramfs_test_reset_bus(fixture);
        ramfs_test_write_u32_le(&msg.payload[28], 4);
        EXPECT_TRUE(
            ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action)
            && ramfs_test_read_u32_le(&action.message.payload[40]) == 4
            && memcmp(fixture->bus.storage, "/etc", 4) == 0
        );
        /* READLINK on non-symlink (root) rejected with MALFORMED. */
        ramfs_test_write_u64_le(&msg.payload[8], root);
        EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_MALFORMED));
        /* RMDIR rejects symlink with NOT_DIRECTORY; UNLINK removes symlink cleanly. */
        msg = ramfs_test_putnode_request(sym_h, 1);
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
        ramfs_test_reset_bus(fixture);
        memcpy(fixture->bus.storage, "slink", 6);
        msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_RMDIR, root, 6);
        EXPECT_TRUE(ramfs_test_failure_preserves_state(fixture, &msg, MICROS_RAMFS_RESULT_NOT_DIRECTORY));
        msg = ramfs_test_unlink_request(MICROS_RAMFS_MESSAGE_UNLINK, root, 6);
        EXPECT_TRUE(ramfs_test_call_expect(fixture, &msg, MICROS_RAMFS_RESULT_OK, &action));
    }
    EXPECT_TRUE(
        fixture->state.node_count == baseline_nodes
        && fixture->state.allocated_block_count == baseline_blocks
        && fixture->state.node_search < MICROS_RAMFS_NODE_CAPACITY
        && fixture->state.block_search < MICROS_RAMFS_BLOCK_CAPACITY
        && micros_ramfs_state_validate(&fixture->state) == MICROS_RAMFS_CORE_OK
    );
    /* RAM03: symlink "." and ".." return EXISTS. */
    {
        struct micros_ipc_message smsg;

        ramfs_test_reset_bus(fixture);
        memcpy(fixture->bus.storage, ".\0/etc", 6);
        smsg = ramfs_test_request(MICROS_RAMFS_MESSAGE_SYMLINK);
        ramfs_test_write_u64_le(&smsg.payload[8], root);
        ramfs_test_write_u32_le(&smsg.payload[16], 4);
        ramfs_test_write_u32_le(&smsg.payload[20], 1);
        ramfs_test_write_u64_le(&smsg.payload[24], 0);
        ramfs_test_write_u32_le(&smsg.payload[32], 2);
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(
                fixture, &smsg, MICROS_RAMFS_RESULT_EXISTS
            )
        );
        ramfs_test_reset_bus(fixture);
        memcpy(fixture->bus.storage, "..\0/etc", 7);
        ramfs_test_write_u32_le(&smsg.payload[32], 3);
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(
                fixture, &smsg, MICROS_RAMFS_RESULT_EXISTS
            )
        );
    }
    return true;
}

bool ramfs_test_handles_create_mkdir_and_capacity_are_exact(
    struct ramfs_test_fixture *fixture
)
{
    struct ramfs_creation_case work;
    work.malformed_name[0] = 'b';
    work.malformed_name[1] = '\0';
    work.malformed_name[2] = 'd';
    work.malformed_name[3] = '\0';
    work.root = micros_ramfs_handle(0, 1);

    return creation_file_and_duplicate(fixture, &work)
        && creation_mkdir_and_parent_authority(fixture, &work)
        && creation_mode_and_range_rejections(fixture, &work)
        && creation_name_and_copy_rejections(fixture, &work)
        && creation_node_capacity(fixture, &work)
        && mutations_truncate_fifo_and_unlink_while_open(fixture);
}

bool ramfs_test_putnode_and_handle_validation_are_exact(
    struct ramfs_test_fixture *fixture
)
{
    struct micros_ramfs_reply_action action;
    struct micros_ipc_message message;
    static const uint8_t motd_path[] = "/etc/motd";
    uint64_t root = micros_ramfs_handle(0, 1);
    uint64_t motd = micros_ramfs_handle(2, 1);
    uint64_t invalid_handles[] = {
        0,
        UINT64_C(1) << 16 | 1,
        micros_ramfs_handle(63, 1),
        micros_ramfs_handle(2, 2),
    };
    size_t index;

    EXPECT_TRUE(ramfs_test_initialize_mounted(fixture));
    for (index = 0; index < 2; ++index) {
        EXPECT_TRUE(
            ramfs_test_lookup_path(
                fixture,
                root,
                root,
                motd_path,
                sizeof(motd_path),
                MICROS_RAMFS_RESULT_OK,
                &action
            )
        );
    }
    EXPECT_TRUE(fixture->state.nodes[2].reference_count == 2);
    message = ramfs_test_putnode_request(motd, 2);
    EXPECT_TRUE(
        ramfs_test_call_expect(fixture, &message, MICROS_RAMFS_RESULT_OK, &action)
    );
    EXPECT_TRUE(fixture->state.nodes[2].reference_count == 0);

    message = ramfs_test_transfer_request(
        MICROS_RAMFS_MESSAGE_READ,
        motd,
        0,
        1,
        0
    );
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &message,
            MICROS_RAMFS_RESULT_REFERENCE
        )
    );
    message = ramfs_test_putnode_request(motd, 1);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &message,
            MICROS_RAMFS_RESULT_REFERENCE
        )
    );
    message = ramfs_test_putnode_request(root, 1);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &message,
            MICROS_RAMFS_RESULT_REFERENCE
        )
    );
    message = ramfs_test_putnode_request(root, 0);
    EXPECT_TRUE(
        ramfs_test_failure_preserves_state(
            fixture,
            &message,
            MICROS_RAMFS_RESULT_RANGE
        )
    );

    for (
        index = 0;
        index < sizeof(invalid_handles) / sizeof(invalid_handles[0]);
        ++index
    ) {
        message = ramfs_test_putnode_request(invalid_handles[index], 1);
        EXPECT_TRUE(
            ramfs_test_failure_preserves_state(
                fixture,
                &message,
                MICROS_RAMFS_RESULT_NODE
            )
        );
    }
    return true;
}
