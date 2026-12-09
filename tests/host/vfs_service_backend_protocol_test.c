#include "tests/host/vfs_service_test_fixture.h"
#include "tests/host/vfs_service_test_suites.h"

#include "micros/spawn.h"
#include "micros/vfs.h"
#include "servers/vfs/vfs_service_core.h"

#include <stdio.h>
#include <string.h>

#define EXPECT_TRUE(expression)                                                                    \
    do {                                                                                           \
        if (!(expression)) {                                                                       \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expression);              \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

static bool ramfs_mount_and_lookup_calls_encode_exactly(void) {
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_ipc_message message;
    memset(&ramfs_request, 0, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_MOUNT;
    EXPECT_TRUE(
        micros_vfs_service_build_ramfs_call(&ramfs_request, &message) == MICROS_VFS_SERVICE_OK &&
        message.type == MICROS_RAMFS_MESSAGE_MOUNT &&
        vfs_service_test_read_u32_le(&message.payload[0]) == MICROS_RAMFS_PROTOCOL_VERSION &&
        vfs_service_test_read_u64_le(&message.payload[4]) == 0 &&
        vfs_service_test_read_u64_le(&message.payload[12]) == 0 &&
        vfs_service_test_read_u64_le(&message.payload[20]) == 0 &&
        vfs_service_test_read_u64_le(&message.payload[28]) == 0 &&
        vfs_service_test_read_u64_le(&message.payload[36]) == 0 &&
        vfs_service_test_read_u32_le(&message.payload[44]) == 0);
    ramfs_request.node = 1;
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_LOOKUP,
        .start = UINT64_C(0x100000000),
        .root = UINT64_C(0x100000000),
        .grant = 9,
        .length = 10,
        .grant_offset = 7,
    };
    EXPECT_TRUE(
        micros_vfs_service_build_ramfs_call(&ramfs_request, &message) == MICROS_VFS_SERVICE_OK &&
        message.type == MICROS_RAMFS_MESSAGE_LOOKUP &&
        vfs_service_test_read_u32_le(&message.payload[0]) == MICROS_RAMFS_PROTOCOL_VERSION &&
        vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.start &&
        vfs_service_test_read_u64_le(&message.payload[16]) == ramfs_request.root &&
        vfs_service_test_read_u32_le(&message.payload[24]) == 9 &&
        vfs_service_test_read_u32_le(&message.payload[28]) == 10 &&
        vfs_service_test_read_u64_le(&message.payload[32]) == 7 &&
        vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    return true;
}

static bool ramfs_create_calls_encode_exactly(void) {
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_ipc_message message;
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_CREATE,
        .node = UINT64_C(0x100000001),
        .mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        .grant = 10,
        .grant_offset = 11,
        .length = 5,
    };
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_CREATE &&
                vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
                vfs_service_test_read_u32_le(&message.payload[16]) == ramfs_request.mode &&
                vfs_service_test_read_u32_le(&message.payload[20]) == 10 &&
                vfs_service_test_read_u64_le(&message.payload[24]) == 11 &&
                vfs_service_test_read_u32_le(&message.payload[32]) == 5 &&
                vfs_service_test_read_u32_le(&message.payload[36]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    ramfs_request.operation = MICROS_VFS_RAMFS_MKDIR;
    ramfs_request.mode = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_MKDIR);
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_SYMLINK,
        .node = UINT64_C(0x100000001),
        .grant = 11,
        .length = 6,
        .count = 9,
        .grant_offset = 0,
        .uid = 1000,
        .gid = 2000,
    };
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_SYMLINK &&
                vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
                vfs_service_test_read_u32_le(&message.payload[16]) == 9 &&
                vfs_service_test_read_u32_le(&message.payload[20]) == 11 &&
                vfs_service_test_read_u64_le(&message.payload[24]) == 0 &&
                vfs_service_test_read_u32_le(&message.payload[32]) == 6 &&
                vfs_service_test_read_u32_le(&message.payload[36]) == 1000 &&
                vfs_service_test_read_u32_le(&message.payload[40]) == 2000);
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_READLINK,
        .node = UINT64_C(0x100000002),
        .grant = 12,
        .count = 32,
        .grant_offset = 0,
    };
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_READLINK &&
                vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
                vfs_service_test_read_u64_le(&message.payload[16]) == 0 &&
                vfs_service_test_read_u32_le(&message.payload[24]) == 12 &&
                vfs_service_test_read_u32_le(&message.payload[28]) == 32 &&
                vfs_service_test_read_u64_le(&message.payload[32]) == 0);
    return true;
}

static bool ramfs_data_calls_encode_exactly(void) {
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_ipc_message message;
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_READ,
        .node = UINT64_C(0x100000002),
        .file_offset = 13,
        .grant = 12,
        .count = 14,
        .grant_offset = 15,
    };
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_READ &&
                vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
                vfs_service_test_read_u64_le(&message.payload[16]) == 13 &&
                vfs_service_test_read_u32_le(&message.payload[24]) == 12 &&
                vfs_service_test_read_u32_le(&message.payload[28]) == 14 &&
                vfs_service_test_read_u64_le(&message.payload[32]) == 15 &&
                vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    ramfs_request.operation = MICROS_VFS_RAMFS_WRITE;
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_WRITE);
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_GETDENTS,
        .node = UINT64_C(0x100000003),
        .cursor = 16,
        .grant = 13,
        .count = MICROS_RAMFS_DIRECTORY_RECORD_SIZE,
        .grant_offset = 17,
    };
    EXPECT_TRUE(
        micros_vfs_service_build_ramfs_call(&ramfs_request, &message) == MICROS_VFS_SERVICE_OK &&
        message.type == MICROS_RAMFS_MESSAGE_GETDENTS &&
        vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
        vfs_service_test_read_u64_le(&message.payload[16]) == 16 &&
        vfs_service_test_read_u32_le(&message.payload[24]) == 13 &&
        vfs_service_test_read_u32_le(&message.payload[28]) == MICROS_RAMFS_DIRECTORY_RECORD_SIZE &&
        vfs_service_test_read_u64_le(&message.payload[32]) == 17 &&
        vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    return true;
}

static bool ramfs_putnode_calls_encode_exactly(void) {
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_ipc_message message;
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_PUTNODE,
        .node = UINT64_C(0x100000004),
        .count = 18,
    };
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_RAMFS_MESSAGE_PUTNODE &&
                vfs_service_test_read_u64_le(&message.payload[8]) == ramfs_request.node &&
                vfs_service_test_read_u32_le(&message.payload[16]) == 18 &&
                vfs_service_test_read_u32_le(&message.payload[20]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[24]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[32]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    ramfs_request.count = 0;
    EXPECT_TRUE(micros_vfs_service_build_ramfs_call(&ramfs_request, &message) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    return true;
}

static bool ramfs_calls_encode_exactly(void) {
    return (ramfs_mount_and_lookup_calls_encode_exactly() && ramfs_create_calls_encode_exactly() &&
            ramfs_data_calls_encode_exactly() && ramfs_putnode_calls_encode_exactly());
}

static bool ramfs_results_decode_exactly(struct vfs_service_test_context *context) {
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response ramfs_response;
    struct micros_ipc_message message;
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_LOOKUP,
        .start = UINT64_C(0x100000000),
        .root = UINT64_C(0x100000000),
        .grant = 9,
        .length = 10,
        .grant_offset = 7,
    };
    memset(&message, 0, sizeof(message));
    message.source = context->ramfs_endpoint;
    message.type = MICROS_RAMFS_MESSAGE_RESULT;
    vfs_service_test_write_u32_le(&message.payload[0], MICROS_RAMFS_PROTOCOL_VERSION);
    vfs_service_test_write_u32_le(&message.payload[4], MICROS_RAMFS_MESSAGE_LOOKUP);
    vfs_service_test_write_u32_le(&message.payload[8], (uint32_t)(int32_t)MICROS_RAMFS_RESULT_OK);
    vfs_service_test_write_u64_le(&message.payload[16], UINT64_C(0x100000002));
    vfs_service_test_write_u64_le(&message.payload[24], 19);
    vfs_service_test_write_u32_le(&message.payload[44], MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644));
    EXPECT_TRUE(micros_vfs_service_decode_ramfs_result(context->ramfs_endpoint, &ramfs_request,
                                                       &message,
                                                       &ramfs_response) == MICROS_VFS_SERVICE_OK &&
                ramfs_response.result == MICROS_RAMFS_RESULT_OK &&
                ramfs_response.node == UINT64_C(0x100000002) && ramfs_response.file_size == 19 &&
                ramfs_response.position == 0 && ramfs_response.count == 0 &&
                ramfs_response.mode == (MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644)));
    message.source = context->tty_endpoint;
    EXPECT_TRUE(micros_vfs_service_decode_ramfs_result(context->ramfs_endpoint, &ramfs_request,
                                                       &message, &ramfs_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    message.source = context->ramfs_endpoint;
    ramfs_request.operation = MICROS_VFS_RAMFS_PUTNODE;
    vfs_service_test_write_u32_le(&message.payload[4], MICROS_RAMFS_MESSAGE_PUTNODE);
    EXPECT_TRUE(micros_vfs_service_decode_ramfs_result(context->ramfs_endpoint, &ramfs_request,
                                                       &message, &ramfs_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    return true;
}

static bool tty_calls_encode_exactly(void) {
    struct micros_vfs_tty_request tty_request = {
        .operation = MICROS_VFS_TTY_SUBMIT_WRITE,
        .grant = 11,
        .request_id = 3,
        .count = 5,
    };
    struct micros_ipc_message message;
    tty_request.count = 0;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    tty_request.grant = MICROS_GRANT_NONE;
    tty_request.count = 1;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                vfs_service_test_read_u32_le(&message.payload[16]) == MICROS_GRANT_NONE);
    tty_request.grant = 11;
    tty_request.count = 5;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_TTY_MESSAGE_SUBMIT_WRITE &&
                vfs_service_test_read_u32_le(&message.payload[0]) == MICROS_TTY_PROTOCOL_VERSION &&
                vfs_service_test_read_u64_le(&message.payload[8]) == 3 &&
                vfs_service_test_read_u32_le(&message.payload[16]) == 11 &&
                vfs_service_test_read_u32_le(&message.payload[20]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[24]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[32]) == 5 &&
                vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    tty_request = (struct micros_vfs_tty_request){
        .operation = MICROS_VFS_TTY_CANCEL,
        .request_id = 3,
    };
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_TTY_MESSAGE_CANCEL &&
                vfs_service_test_read_u64_le(&message.payload[8]) == 3 &&
                vfs_service_test_read_u64_le(&message.payload[16]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[24]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[32]) == 0 &&
                vfs_service_test_read_u64_le(&message.payload[40]) == 0);
    tty_request.operation = MICROS_VFS_TTY_COLLECT;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                    MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_TTY_MESSAGE_COLLECT);
    tty_request.grant = 1;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    tty_request = (struct micros_vfs_tty_request){
        .operation = MICROS_VFS_TTY_CLOCK,
        .request_id = UINT64_MAX,
    };
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) == MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_TTY_MESSAGE_CLOCK &&
                vfs_service_test_read_u64_le(&message.payload[8]) == UINT64_MAX);
    tty_request.flags = 1;
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    return true;
}

static bool tty_results_decode_exactly(struct vfs_service_test_context *context) {
    struct micros_vfs_tty_request tty_request;
    struct micros_vfs_tty_response tty_response;
    struct micros_ipc_message message;
    tty_request = (struct micros_vfs_tty_request){
        .operation = MICROS_VFS_TTY_SUBMIT_WRITE,
        .grant = 11,
        .request_id = 3,
        .count = 5,
    };
    memset(&message, 0, sizeof(message));
    message.source = context->tty_endpoint;
    message.type = MICROS_TTY_MESSAGE_RESULT;
    vfs_service_test_write_u32_le(&message.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    vfs_service_test_write_u32_le(&message.payload[4], MICROS_TTY_MESSAGE_SUBMIT_WRITE);
    vfs_service_test_write_u32_le(&message.payload[8], (uint32_t)(int32_t)MICROS_TTY_RESULT_OK);
    vfs_service_test_write_u64_le(&message.payload[16], 3);
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) == MICROS_VFS_SERVICE_OK &&
                tty_response.result == MICROS_TTY_RESULT_OK && tty_response.request_id == 3 &&
                tty_response.transferred_count == 0);
    message.payload[32] = 1;
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    message.payload[32] = 0;
    vfs_service_test_write_u64_le(&message.payload[24], 1);
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    tty_request = (struct micros_vfs_tty_request){
        .operation = MICROS_VFS_TTY_CLOCK,
        .request_id = UINT64_MAX,
    };
    memset(&message, 0, sizeof(message));
    message.source = context->tty_endpoint;
    message.type = MICROS_TTY_MESSAGE_RESULT;
    vfs_service_test_write_u32_le(&message.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    vfs_service_test_write_u32_le(&message.payload[4], MICROS_TTY_MESSAGE_CLOCK);
    vfs_service_test_write_u32_le(&message.payload[8], (uint32_t)(int32_t)MICROS_TTY_RESULT_OK);
    vfs_service_test_write_u64_le(&message.payload[16], UINT64_MAX);
    vfs_service_test_write_u64_le(&message.payload[24], UINT64_C(0x123456789abcdef));
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) == MICROS_VFS_SERVICE_OK &&
                tty_response.result == MICROS_TTY_RESULT_OK &&
                tty_response.transferred_count == UINT64_C(0x123456789abcdef));
    vfs_service_test_write_u64_le(&message.payload[40], 1);
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    tty_request = (struct micros_vfs_tty_request){
        .operation = MICROS_VFS_TTY_POLL,
        .request_id = UINT64_MAX,
    };
    EXPECT_TRUE(micros_vfs_service_build_tty_call(&tty_request, &message) == MICROS_VFS_SERVICE_OK &&
                message.type == MICROS_TTY_MESSAGE_POLL);
    memset(&message, 0, sizeof(message));
    message.source = context->tty_endpoint;
    message.type = MICROS_TTY_MESSAGE_RESULT;
    vfs_service_test_write_u32_le(&message.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    vfs_service_test_write_u32_le(&message.payload[4], MICROS_TTY_MESSAGE_POLL);
    vfs_service_test_write_u32_le(&message.payload[8], (uint32_t)(int32_t)MICROS_TTY_RESULT_OK);
    vfs_service_test_write_u64_le(&message.payload[16], UINT64_MAX);
    vfs_service_test_write_u64_le(&message.payload[24], 1);
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) == MICROS_VFS_SERVICE_OK &&
                tty_response.result == MICROS_TTY_RESULT_OK && tty_response.transferred_count == 1);
    vfs_service_test_write_u64_le(&message.payload[24], 2);
    EXPECT_TRUE(micros_vfs_service_decode_tty_result(context->tty_endpoint, &tty_request, &message,
                                                     &tty_response) ==
                MICROS_VFS_SERVICE_ERROR_INVARIANT);
    {
        struct micros_vfs_result_action stat_sym = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_STAT,
            .reply_token = 77,
            .result = MICROS_VFS_RESULT_OK,
            .mode = MICROS_VFS_MODE_SYMLINK | 0777U,
            .transferred_count = 5,
            .position = (UINT64_C(1) << 32) | 3U,
        };
        struct micros_ipc_message built;

        EXPECT_TRUE(micros_vfs_service_build_result(&stat_sym, &built) == MICROS_VFS_SERVICE_OK);
        stat_sym.request_type = MICROS_VFS_MESSAGE_FSTAT;
        EXPECT_TRUE(micros_vfs_service_build_result(&stat_sym, &built)
                    == MICROS_VFS_SERVICE_ERROR_INVARIANT);
        stat_sym = (struct micros_vfs_result_action){
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_READLINK,
            .reply_token = 78,
            .result = MICROS_VFS_RESULT_OK,
            .transferred_count = 5,
        };
        EXPECT_TRUE(micros_vfs_service_build_result(&stat_sym, &built) == MICROS_VFS_SERVICE_OK);

        /* FLOCK decode (including signed negative offsets) & build_result validation. */
        struct micros_ipc_message flock_msg = {
            .source = UINT32_C(0x1007),
            .type = MICROS_VFS_MESSAGE_FLOCK,
            .reply_token = 79,
        };
        struct micros_vfs_request flock_req;
        vfs_service_test_write_u32_le(&flock_msg.payload[0], MICROS_VFS_PROTOCOL_VERSION);
        vfs_service_test_write_u32_le(&flock_msg.payload[8], 4);
        vfs_service_test_write_u32_le(&flock_msg.payload[12], MICROS_VFS_FLOCK_SETLK);
        vfs_service_test_write_u32_le(
            &flock_msg.payload[16], ((uint32_t)MICROS_VFS_SEEK_END << 16) | MICROS_VFS_LOCK_WR
        );
        vfs_service_test_write_u64_le(&flock_msg.payload[24], (uint64_t)(int64_t)-8);
        vfs_service_test_write_u64_le(&flock_msg.payload[32], (uint64_t)(int64_t)-4);
        EXPECT_TRUE(micros_vfs_service_decode_request(&flock_msg, &flock_req) == MICROS_VFS_PROTOCOL_OK
                    && flock_req.descriptor == 4 && flock_req.command == MICROS_VFS_FLOCK_SETLK
                    && flock_req.seek_offset == -8 && flock_req.lock_length == -4);
        struct micros_vfs_result_action flock_res = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_FLOCK,
            .reply_token = 79,
            .result = MICROS_VFS_RESULT_OK,
            .descriptor = MICROS_VFS_LOCK_WR,
            .transferred_count = 10,
            .position = 20,
            .uid = 42,
            .gid = 1,
        };
        EXPECT_TRUE(micros_vfs_service_build_result(&flock_res, &built) == MICROS_VFS_SERVICE_OK);
        flock_res.descriptor = MICROS_VFS_LOCK_UN;
        flock_res.transferred_count = 0;
        flock_res.position = 0;
        EXPECT_TRUE(micros_vfs_service_build_result(&flock_res, &built)
                    == MICROS_VFS_SERVICE_ERROR_INVARIANT);
        flock_res.uid = 0;
        flock_res.gid = 0;
        EXPECT_TRUE(micros_vfs_service_build_result(&flock_res, &built) == MICROS_VFS_SERVICE_OK);

        /* POLL decode & build_result validation (32-bit masks, ADR-0193). */
        struct micros_ipc_message poll_msg = {
            .source = UINT32_C(0x1007),
            .type = MICROS_VFS_MESSAGE_POLL,
            .reply_token = 80,
        };
        struct micros_vfs_request poll_req;
        vfs_service_test_write_u32_le(&poll_msg.payload[0], MICROS_VFS_PROTOCOL_VERSION);
        vfs_service_test_write_u32_le(&poll_msg.payload[4], MICROS_VFS_POLL_BLOCK);
        vfs_service_test_write_u32_le(&poll_msg.payload[8], UINT32_C(0x00100005));
        vfs_service_test_write_u32_le(&poll_msg.payload[12], UINT32_C(0x00200008));
        vfs_service_test_write_u32_le(&poll_msg.payload[16], UINT32_C(0x0030000f));
        EXPECT_TRUE(micros_vfs_service_decode_request(&poll_msg, &poll_req) == MICROS_VFS_PROTOCOL_OK
                    && poll_req.flags == MICROS_VFS_POLL_BLOCK
                    && poll_req.command == UINT32_C(0x00100005)
                    && poll_req.argument == UINT32_C(0x00200008)
                    && poll_req.count == UINT32_C(0x0030000f));
        struct micros_vfs_result_action poll_res = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_POLL,
            .reply_token = 80,
            .result = MICROS_VFS_RESULT_OK,
            .mode = UINT32_C(0x80000004),
            .transferred_count = UINT64_C(0x0010000100200002),
            .position = UINT64_C(0x0001000200080001),
        };
        EXPECT_TRUE(micros_vfs_service_build_result(&poll_res, &built) == MICROS_VFS_SERVICE_OK);
        poll_res.descriptor = 1;
        EXPECT_TRUE(micros_vfs_service_build_result(&poll_res, &built)
                    == MICROS_VFS_SERVICE_ERROR_INVARIANT);
    }
    {
        struct micros_ipc_message sock_msg = {
            .type = MICROS_VFS_MESSAGE_SOCKET,
            .source = context->application_endpoint,
            .reply_token = 81,
        };
        struct micros_vfs_request sock_req;
        vfs_service_test_write_u32_le(&sock_msg.payload[0], MICROS_VFS_PROTOCOL_VERSION);
        vfs_service_test_write_u32_le(&sock_msg.payload[8], 4);
        vfs_service_test_write_u32_le(&sock_msg.payload[12], MICROS_VFS_SOCKET_SEND);
        vfs_service_test_write_u32_le(&sock_msg.payload[16], MICROS_VFS_MSG_DONTWAIT);
        vfs_service_test_write_u32_le(&sock_msg.payload[20], 9);
        vfs_service_test_write_u32_le(&sock_msg.payload[32], MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 8);
        EXPECT_TRUE(micros_vfs_service_decode_request(&sock_msg, &sock_req) == MICROS_VFS_PROTOCOL_OK
                    && sock_req.descriptor == 4 && sock_req.command == MICROS_VFS_SOCKET_SEND
                    && sock_req.argument == MICROS_VFS_MSG_DONTWAIT && sock_req.grant == 9
                    && sock_req.count == MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 8);
        sock_msg.payload[40] = 1;
        EXPECT_TRUE(micros_vfs_service_decode_request(&sock_msg, &sock_req)
                    == MICROS_VFS_PROTOCOL_MALFORMED);
        struct micros_ipc_message built;
        struct micros_vfs_result_action sock_res = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_SOCKET,
            .reply_token = 81,
            .result = MICROS_VFS_RESULT_OK,
            .descriptor = 3,
            .mode = 4,
        };
        EXPECT_TRUE(micros_vfs_service_build_result(&sock_res, &built) == MICROS_VFS_SERVICE_OK);
        sock_res.descriptor = 5;
        EXPECT_TRUE(micros_vfs_service_build_result(&sock_res, &built)
                    == MICROS_VFS_SERVICE_ERROR_INVARIANT);
    }
    return true;
}

static bool backend_protocol_is_exact(struct vfs_service_test_context *context) {
    return (ramfs_calls_encode_exactly() && ramfs_results_decode_exactly(context) &&
            tty_calls_encode_exactly() && tty_results_decode_exactly(context));
}

bool vfs_service_backend_protocol_run(struct vfs_service_test_context *context) {
    return backend_protocol_is_exact(context);
}
