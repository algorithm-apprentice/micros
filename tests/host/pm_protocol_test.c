#include "tests/host/pm_test_internal.h"
#include "micros/spawn.h"

struct pm_protocol_case {
    struct micros_ipc_message message;
    struct micros_pm_request request;
    struct micros_pm_request sentinel;
    struct micros_ipc_message result;
    struct micros_ipc_message result_sentinel;
};

static bool check_successful_requests(struct pm_protocol_case *context)
{
    EXPECT_TRUE(
        MICROS_PM_PROCESS_CAPACITY == 64
        && MICROS_PM_PROTOCOL_VERSION == 1
        && sizeof(struct micros_pm_reservation_result) == 32
    );
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_OK
        && context->request.type == MICROS_PM_MESSAGE_EXIT
        && context->request.source == context->message.source
        && context->request.reply_token == context->message.reply_token
        && context->request.flags == 0
        && context->request.exit_code == -19
        && context->request.child_pid == 0
    );
    context->message = pm_test_wait_request(MICROS_PM_WAIT_NOHANG, UINT64_C(45));
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_OK
        && context->request.type == MICROS_PM_MESSAGE_WAIT
        && context->request.flags == MICROS_PM_WAIT_NOHANG
        && context->request.child_pid == UINT64_C(45)
        && context->request.exit_code == 0
    );
    context->message = pm_test_spawn_request(UINT32_C(0x1234), MICROS_SPAWN_REQUEST_SIZE_MIN);
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_OK
        && context->request.type == MICROS_PM_MESSAGE_SPAWN
        && context->request.flags == 0
        && context->request.grant == UINT32_C(0x1234)
        && context->request.request_size == MICROS_SPAWN_REQUEST_SIZE_MIN
        && context->request.child_pid == 0
        && context->request.exit_code == 0
    );
    context->message = pm_test_spawn_request(UINT32_MAX, MICROS_SPAWN_REQUEST_SIZE_MIN);
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_OK
        && context->request.grant == UINT32_MAX
    );
    context->message = pm_test_spawn_request(1, 4096);
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_OK
        && context->request.request_size == 4096
    );
    return true;
}

static bool check_rejected_requests(struct pm_protocol_case *context)
{
    size_t index;

    memset(&context->sentinel, 0xa5, sizeof(context->sentinel));
    context->request = context->sentinel;
    context->message.type = UINT32_C(0x000100ff);
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_BAD_TYPE
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    context->message = pm_test_wait_request(0, 0);
    pm_test_write_u32_le(&context->message.payload[0], 2);
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_BAD_VERSION
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    context->message = pm_test_wait_request(UINT32_C(0x10), 0);
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_MALFORMED
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    context->message = pm_test_spawn_request(1, MICROS_SPAWN_REQUEST_SIZE_MIN - 1);
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_MALFORMED
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    context->message = pm_test_spawn_request(1, 4097);
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_MALFORMED
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    context->message = pm_test_spawn_request(1, MICROS_SPAWN_REQUEST_SIZE_MIN);
    pm_test_write_u32_le(&context->message.payload[4], 1);
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_MALFORMED
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );
    for (index = 0; index < 32; ++index) {
        context->message = pm_test_spawn_request(1, 256);
        pm_test_write_u32_le(
            &context->message.payload[4],
            UINT32_C(1) << index
        );
        context->request = context->sentinel;
        EXPECT_TRUE(
            micros_pm_decode_request(&context->message, &context->request)
                == MICROS_PM_PROTOCOL_MALFORMED
            && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
        );
    }
    for (index = 16; index < sizeof(context->message.payload); ++index) {
        context->message = pm_test_spawn_request(1, 256);
        context->message.payload[index] = 1;
        context->request = context->sentinel;
        EXPECT_TRUE(
            micros_pm_decode_request(&context->message, &context->request)
                == MICROS_PM_PROTOCOL_MALFORMED
            && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
        );
    }
    context->message = pm_test_wait_request(0, 0);
    context->message.reply_token = 0;
    context->request = context->sentinel;
    EXPECT_TRUE(
        micros_pm_decode_request(&context->message, &context->request)
            == MICROS_PM_PROTOCOL_INVARIANT
        && memcmp(&context->request, &context->sentinel, sizeof(context->request)) == 0
    );

    return true;
}

static bool check_wait_and_error_results(struct pm_protocol_case *context)
{
    memset(&context->result_sentinel, 0xa5, sizeof(context->result_sentinel));
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_WAIT,
            MICROS_PM_RESULT_OK,
            UINT64_C(0x0102030405060708),
            MICROS_PM_EXIT_NORMAL,
            -23,
            &context->result
        ) == MICROS_PM_MODEL_OK
        && context->result.source == 0
        && context->result.type == MICROS_PM_MESSAGE_RESULT
        && context->result.reply_token == 0
        && pm_test_read_u32_le(&context->result.payload[0])
            == MICROS_PM_PROTOCOL_VERSION
        && pm_test_read_u32_le(&context->result.payload[4])
            == MICROS_PM_MESSAGE_WAIT
        && (int32_t)pm_test_read_u32_le(&context->result.payload[8])
            == MICROS_PM_RESULT_OK
        && pm_test_read_u32_le(&context->result.payload[12]) == 0
        && pm_test_read_u64_le(&context->result.payload[16])
            == UINT64_C(0x0102030405060708)
        && pm_test_read_u32_le(&context->result.payload[24])
            == MICROS_PM_EXIT_NORMAL
        && (int32_t)pm_test_read_u32_le(&context->result.payload[28]) == -23
    );
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_WAIT,
            MICROS_PM_RESULT_NO_CHILD,
            1,
            MICROS_PM_EXIT_NORMAL,
            0,
            &context->result
        ) == MICROS_PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->result, &context->result_sentinel, sizeof(context->result)) == 0
    );
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_RESULT,
            MICROS_PM_RESULT_BAD_TYPE,
            0,
            MICROS_PM_EXIT_NONE,
            0,
            &context->result
        ) == MICROS_PM_MODEL_OK
        && context->result.type == MICROS_PM_MESSAGE_RESULT
        && pm_test_read_u32_le(&context->result.payload[4])
            == MICROS_PM_MESSAGE_RESULT
        && (int32_t)pm_test_read_u32_le(&context->result.payload[8])
            == MICROS_PM_RESULT_BAD_TYPE
    );
    return true;
}

static bool check_spawn_results(struct pm_protocol_case *context)
{
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_SPAWN,
            MICROS_PM_RESULT_OK,
            UINT64_C(0x0102030405060708),
            MICROS_PM_EXIT_NONE,
            0,
            &context->result
        ) == MICROS_PM_MODEL_OK
        && pm_test_read_u32_le(&context->result.payload[4])
            == MICROS_PM_MESSAGE_SPAWN
        && (int32_t)pm_test_read_u32_le(&context->result.payload[8])
            == MICROS_PM_RESULT_OK
        && pm_test_read_u64_le(&context->result.payload[16])
            == UINT64_C(0x0102030405060708)
        && pm_test_read_u32_le(&context->result.payload[24])
            == MICROS_PM_EXIT_NONE
        && pm_test_read_u32_le(&context->result.payload[28]) == 0
    );
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_SPAWN,
            MICROS_PM_RESULT_OK,
            0,
            MICROS_PM_EXIT_NONE,
            0,
            &context->result
        ) == MICROS_PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->result, &context->result_sentinel, sizeof(context->result)) == 0
    );
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_SPAWN,
            MICROS_PM_RESULT_DESCRIPTOR,
            0,
            MICROS_PM_EXIT_NONE,
            0,
            &context->result
        ) == MICROS_PM_MODEL_OK
        && (int32_t)pm_test_read_u32_le(&context->result.payload[8])
            == MICROS_PM_RESULT_DESCRIPTOR
        && pm_test_bytes_are_zero(&context->result.payload[12], 36)
    );
    context->result = context->result_sentinel;
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_SPAWN,
            MICROS_PM_RESULT_DESCRIPTOR,
            1,
            MICROS_PM_EXIT_NONE,
            0,
            &context->result
        ) == MICROS_PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->result, &context->result_sentinel, sizeof(context->result)) == 0
    );
    return true;
}

static bool check_job_control_protocol(struct pm_protocol_case *context)
{
    struct micros_ipc_message msg;

    /* SETPGID valid & malformed trailing byte. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_SETPGID;
    msg.reply_token = 701;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u64_le(&msg.payload[8], 4);
    pm_test_write_u64_le(&msg.payload[16], 4);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.type == MICROS_PM_MESSAGE_SETPGID
        && context->request.child_pid == 4
        && context->request.secondary_id == 4
    );
    msg.payload[24] = 1;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    /* GETPGID and GETSID valid & malformed flags. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_GETPGID;
    msg.reply_token = 702;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u64_le(&msg.payload[8], 9);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.child_pid == 9
    );
    msg.type = MICROS_PM_MESSAGE_GETSID;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.child_pid == 9
    );
    msg.payload[4] = 1;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    /* SETSID valid & non-zero payload rejected. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_SETSID;
    msg.reply_token = 703;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
    );
    msg.payload[8] = 1;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    /* TCGETPGRP and TCSETPGRP valid & malformed. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_TCGETPGRP;
    msg.reply_token = 704;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], 2);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == 2
    );
    msg.payload[8] = 1;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_TCSETPGRP;
    msg.reply_token = 705;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], 0);
    pm_test_write_u64_le(&msg.payload[8], 5);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == 0
        && context->request.child_pid == 5
    );
    msg.payload[16] = 1;
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    /* KILL target_scope: PID, PGID, ALL valid; invalid scope or non-zero pid on ALL rejected. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 706;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_SIGTERM);
    pm_test_write_u64_le(&msg.payload[8], 5);
    pm_test_write_u32_le(&msg.payload[16], MICROS_PM_KILL_TARGET_PGID);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.target_scope == MICROS_PM_KILL_TARGET_PGID
        && context->request.child_pid == 5
    );
    pm_test_write_u32_le(&msg.payload[16], MICROS_PM_KILL_TARGET_ALL);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );
    pm_test_write_u64_le(&msg.payload[8], 0);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.target_scope == MICROS_PM_KILL_TARGET_ALL
    );
    pm_test_write_u32_le(&msg.payload[16], 99);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED
    );

    /* Result encoding for GETPGID/SETSID/TCGETPGRP/SETPGID/TCSETPGRP + NOT_TTY error. */
    EXPECT_TRUE(
        micros_pm_build_result(
            MICROS_PM_MESSAGE_TCGETPGRP, MICROS_PM_RESULT_OK,
            5, MICROS_PM_EXIT_NONE, 0, &context->result
        ) == MICROS_PM_MODEL_OK
        && pm_test_read_u64_le(&context->result.payload[16]) == 5
        && micros_pm_build_result(
            MICROS_PM_MESSAGE_TCGETPGRP, MICROS_PM_RESULT_NOT_TTY,
            0, MICROS_PM_EXIT_NONE, 0, &context->result
        ) == MICROS_PM_MODEL_OK
        && (int32_t)pm_test_read_u32_le(&context->result.payload[8]) == MICROS_PM_RESULT_NOT_TTY
        && micros_pm_build_result(
            MICROS_PM_MESSAGE_SETPGID, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, &context->result
        ) == MICROS_PM_MODEL_OK
        && micros_pm_build_result(
            MICROS_PM_MESSAGE_SETPGID, MICROS_PM_RESULT_OK,
            5, MICROS_PM_EXIT_NONE, 0, &context->result
        ) == MICROS_PM_MODEL_ERROR_ARGUMENT
    );

    /* Credential requests: GETCRED, SETUID, SETGID, GROUPS positive & negative cases. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_GETCRED;
    msg.reply_token = 710;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    msg.payload[8] = 1;
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_SETUID;
    msg.reply_token = 711;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_CRED_SET_REUID);
    pm_test_write_u32_le(&msg.payload[8], 1000);
    pm_test_write_u32_le(&msg.payload[12], MICROS_CRED_NO_CHANGE);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_PM_CRED_SET_REUID
        && context->request.cred_a == 1000
        && context->request.cred_b == MICROS_CRED_NO_CHANGE
    );
    msg.payload[16] = 1;
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_GROUPS;
    msg.reply_token = 712;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_GROUPS_SET);
    pm_test_write_u32_le(&msg.payload[8], 2);
    pm_test_write_u32_le(&msg.payload[12], 100);
    pm_test_write_u32_le(&msg.payload[16], 200);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.cred_count == 2
        && context->request.cred_groups[0] == 100
        && context->request.cred_groups[1] == 200
    );
    pm_test_write_u32_le(&msg.payload[20], 300);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    {
        static const uint32_t g[MICROS_CRED_GROUPS_MAX] = {10, 20, 0, 0, 0, 0, 0, 0};

        EXPECT_TRUE(
            micros_pm_build_cred_result(
                MICROS_PM_RESULT_OK, 2, 1000, 0, 1000, 2000, 3000, 2000, &context->result
            ) == MICROS_PM_MODEL_OK
            && pm_test_read_u32_le(&context->result.payload[12]) == 2
            && pm_test_read_u32_le(&context->result.payload[16]) == 1000
            && pm_test_read_u32_le(&context->result.payload[20]) == 0
            && pm_test_read_u32_le(&context->result.payload[24]) == 1000
            && pm_test_read_u32_le(&context->result.payload[28]) == 2000
            && pm_test_read_u32_le(&context->result.payload[32]) == 3000
            && pm_test_read_u32_le(&context->result.payload[36]) == 2000
            && micros_pm_build_groups_result(
                MICROS_PM_RESULT_OK, 2, g, &context->result
            ) == MICROS_PM_MODEL_OK
            && pm_test_read_u32_le(&context->result.payload[12]) == 2
            && pm_test_read_u32_le(&context->result.payload[16]) == 10
            && pm_test_read_u32_le(&context->result.payload[20]) == 20
        );
    }

    /* Clock/timer/sleep requests: CLOCK, NANOSLEEP, ITIMER, TIMER positive & negative cases. */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_CLOCK;
    msg.reply_token = 720;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
    pm_test_write_u32_le(&msg.payload[8], MICROS_CLOCK_REALTIME);
    pm_test_write_u64_le(&msg.payload[16], 100);
    pm_test_write_u64_le(&msg.payload[24], 500);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.time_arg0 == MICROS_CLOCK_REALTIME
        && context->request.time_val0 == 100
        && context->request.time_val1 == 500
    );
    pm_test_write_u32_le(&msg.payload[8], MICROS_CLOCK_MONOTONIC);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    pm_test_write_u32_le(&msg.payload[8], MICROS_CLOCK_REALTIME);
    pm_test_write_u64_le(&msg.payload[24], MICROS_CLOCK_NS_PER_SEC);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_NANOSLEEP;
    msg.reply_token = 721;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_CLOCK_MONOTONIC);
    pm_test_write_u32_le(&msg.payload[8], MICROS_TIMER_ABSTIME);
    pm_test_write_u64_le(&msg.payload[16], 1);
    pm_test_write_u64_le(&msg.payload[24], 250000000);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_CLOCK_MONOTONIC
        && context->request.time_arg0 == MICROS_TIMER_ABSTIME
    );
    pm_test_write_u32_le(&msg.payload[4], MICROS_CLOCK_PROCESS_CPUTIME_ID);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_ITIMER;
    msg.reply_token = 722;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_ITIMER_SET);
    pm_test_write_u32_le(&msg.payload[8], MICROS_ITIMER_REAL);
    pm_test_write_u64_le(&msg.payload[16], 10000000);
    pm_test_write_u64_le(&msg.payload[24], 5000000);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    pm_test_write_u32_le(&msg.payload[8], MICROS_ITIMER_VIRTUAL);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    pm_test_write_u32_le(&msg.payload[8], MICROS_ITIMER_PROF);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    pm_test_write_u32_le(&msg.payload[8], 3);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    /* WAIT with MICROS_PM_WAIT_RUSAGE (requires grant != 0), WAITID bits, & undefined bit 0x100 */
    msg = pm_test_wait_request(MICROS_PM_WAIT_RUSAGE, 2);
    pm_test_write_u32_le(&msg.payload[24], 7);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.grant == 7
    );
    msg = pm_test_wait_request(MICROS_PM_WAIT_RUSAGE | MICROS_PM_WAIT_NOWAIT, 2);
    pm_test_write_u32_le(&msg.payload[24], 7);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    msg = pm_test_wait_request(
        MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_NOWAIT | MICROS_PM_WAIT_WAITID, 0
    );
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    msg = pm_test_wait_request(UINT32_C(0x100), 0);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    /* GETRUSAGE, RLIMIT, PTRACE */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_GETRUSAGE;
    msg.reply_token = 730;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_RUSAGE_CHILDREN);
    pm_test_write_u32_le(&msg.payload[8], 9);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_PM_RUSAGE_CHILDREN
        && context->request.grant == 9
    );
    pm_test_write_u32_le(&msg.payload[4], 2);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 731;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_RLIMIT_CORE);
    pm_test_write_u64_le(&msg.payload[16], 4096);
    pm_test_write_u64_le(&msg.payload[24], 8192);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.time_val0 == 4096
        && context->request.time_val1 == 8192
    );
    pm_test_write_u64_le(&msg.payload[16], 9000); /* cur > max -> MALFORMED */
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_RLIMIT_FSIZE);
    pm_test_write_u64_le(&msg.payload[16], 1024);
    pm_test_write_u64_le(&msg.payload[24], MICROS_PM_RLIM_INFINITY);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.time_arg0 == MICROS_PM_RLIMIT_FSIZE
        && context->request.time_val0 == 1024
        && context->request.time_val1 == MICROS_PM_RLIM_INFINITY
    );
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_RLIMIT_DATA);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_RLIMIT_CPU);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK);
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_RLIMIT_MAX + 1U);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 732;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_PTRACE_GETREGS);
    pm_test_write_u64_le(&msg.payload[8], 2);
    pm_test_write_u32_le(&msg.payload[32], 11);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.child_pid == 2
        && context->request.grant == 11
    );
    pm_test_write_u32_le(&msg.payload[32], 0);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    /* PTRACE_SYSCALL / SETOPTIONS / GETEVENTMSG decode */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 722;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_PTRACE_SYSCALL);
    pm_test_write_u64_le(&msg.payload[8], 2);
    pm_test_write_u64_le(&msg.payload[24], MICROS_SIGUSR1);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_PM_PTRACE_SYSCALL
        && context->request.child_pid == 2
        && context->request.time_val1 == MICROS_SIGUSR1
    );
    pm_test_write_u64_le(&msg.payload[24], MICROS_SIGNAL_MAX + 1);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_PTRACE_SETOPTIONS);
    pm_test_write_u64_le(&msg.payload[24], MICROS_PM_PTRACE_O_TRACESYSGOOD);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_PM_PTRACE_SETOPTIONS
        && context->request.time_val1 == MICROS_PM_PTRACE_O_TRACESYSGOOD
    );
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_PTRACE_GETEVENTMSG);
    pm_test_write_u64_le(&msg.payload[24], 0);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.flags == MICROS_PM_PTRACE_GETEVENTMSG
    );
    pm_test_write_u64_le(&msg.payload[24], 1);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_TIMER;
    msg.reply_token = 723;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_TIMER_CREATE);
    pm_test_write_u32_le(&msg.payload[8], MICROS_CLOCK_MONOTONIC);
    pm_test_write_u32_le(&msg.payload[12], MICROS_SIGUSR1);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.time_arg0 == MICROS_CLOCK_MONOTONIC
        && context->request.time_arg1 == MICROS_SIGUSR1
    );
    pm_test_write_u32_le(&msg.payload[12], 99);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);

    /* MICROS_PM_MESSAGE_SHUTDOWN decode */
    memset(&msg, 0, sizeof(msg));
    msg.source = 7;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 740;
    pm_test_write_u32_le(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_SHUTDOWN_POWEROFF);
    pm_test_write_u32_le(&msg.payload[8], MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE);
    pm_test_write_u32_le(&msg.payload[12], 500);
    EXPECT_TRUE(
        micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_OK
        && context->request.time_arg0 == MICROS_PM_SHUTDOWN_POWEROFF
        && context->request.flags == MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE
        && context->request.signal_number == 500
    );
    pm_test_write_u32_le(&msg.payload[4], 0);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    pm_test_write_u32_le(&msg.payload[4], MICROS_PM_SHUTDOWN_REBOOT);
    pm_test_write_u32_le(&msg.payload[8], 0x2);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    pm_test_write_u32_le(&msg.payload[8], 0);
    pm_test_write_u32_le(&msg.payload[12], MICROS_PM_SHUTDOWN_GRACE_MAX_MS + 1);
    EXPECT_TRUE(micros_pm_decode_request(&msg, &context->request) == MICROS_PM_PROTOCOL_MALFORMED);
    return true;
}

bool test_protocol_contract(void)
{
    struct pm_protocol_case context;

    context.message = pm_test_exit_request(-19);
    return (
        check_successful_requests(&context)
        && check_rejected_requests(&context)
        && check_wait_and_error_results(&context)
        && check_spawn_results(&context)
        && check_job_control_protocol(&context)
    );
}
