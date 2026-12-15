#include "tests/host/pm_control_test_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/endpoint.h"
#include "micros/sv39.h"

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static bool decode_failure_preserves_request(
    struct micros_syscall_arguments arguments
)
{
    struct micros_pm_control_request request;
    struct micros_pm_control_request sentinel;

    memset(&sentinel, 0xa5, sizeof(sentinel));
    request = sentinel;
    return (
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_ARGUMENT
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
}

static bool test_contract_constants(void)
{
    EXPECT_TRUE(
        MICROS_SYSCALL_ABI_PM_CONTROL == 13
        && MICROS_PM_CONTROL_RESERVE == 1
        && MICROS_PM_CONTROL_ABORT_RESERVED == 2
        && MICROS_PM_CONTROL_PREPARE_EXECUTION == 3
        && MICROS_PM_CONTROL_ABORT_PREPARED == 4
        && MICROS_PM_CONTROL_ACTIVATE == 5
        && MICROS_PM_CONTROL_EXIT_BEGIN == 6
        && MICROS_PM_CONTROL_EXIT_DETACH == 7
        && MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS == 8
        && MICROS_PM_RESERVATION_VERSION == 1
        && MICROS_PM_RESERVATION_SIZE == 32
        && MICROS_PM_PREPARED_VERSION == 1
        && MICROS_PM_PREPARED_SIZE == 32
        && MICROS_PM_EXIT_BEGIN_VERSION == 1
        && MICROS_PM_EXIT_BEGIN_SIZE == 32
        && sizeof(struct micros_pm_prepared_result) == 32
        && offsetof(
            struct micros_pm_prepared_result,
            prepared_token
        ) == 8
        && offsetof(
            struct micros_pm_prepared_result,
            endpoint
        ) == 16
        && sizeof(struct micros_pm_exit_begin_result) == 32
        && offsetof(
            struct micros_pm_exit_begin_result,
            exit_token
        ) == 8
    );
    return true;
}

static bool test_reservation_decodes(void)
{
    struct micros_pm_control_request request;
    struct micros_syscall_arguments arguments = {
        .a0 = MICROS_PM_CONTROL_RESERVE,
        .a1 = MICROS_USER_VIRTUAL_BASE + 8,
        .a2 = MICROS_PM_RESERVATION_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };

    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_RESERVE
        && request.output_address == arguments.a1
        && request.transaction == 0
    );
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_ABORT_RESERVED,
        .a1 = UINT64_C(0xfedcba9876543210),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_ABORT_RESERVED
        && request.output_address == 0
        && request.transaction == arguments.a1
    );
    return true;
}

static bool test_execution_decodes(void)
{
    struct micros_pm_control_request request;
    struct micros_syscall_arguments arguments = {
        .a0 = MICROS_PM_CONTROL_PREPARE_EXECUTION,
        .a1 = UINT64_C(0x10),
        .a2 = UINT64_C(0x20),
        .a3 = UINT64_C(0x30),
        .a4 = MICROS_USER_VIRTUAL_BASE + 8,
        .a5 = MICROS_PM_PREPARED_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };

    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_PREPARE_EXECUTION
        && request.transaction == arguments.a1
        && request.load_token == arguments.a2
        && request.mapping_generation == arguments.a3
        && request.output_address == arguments.a4
        && request.prepared_token == 0
        && request.endpoint == MICROS_ENDPOINT_NONE
    );
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_ABORT_PREPARED,
        .a1 = UINT64_C(0x10),
        .a2 = UINT64_C(0x20),
        .a3 = UINT64_C(0x30),
        .a4 = UINT64_C(0x40),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_ABORT_PREPARED
        && request.transaction == arguments.a1
        && request.load_token == arguments.a2
        && request.mapping_generation == arguments.a3
        && request.prepared_token == arguments.a4
        && request.output_address == 0
        && request.endpoint == MICROS_ENDPOINT_NONE
    );
    arguments.a0 = MICROS_PM_CONTROL_ACTIVATE;
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_ACTIVATE
        && request.transaction == arguments.a1
        && request.load_token == arguments.a2
        && request.mapping_generation == arguments.a3
        && request.prepared_token == arguments.a4
        && request.output_address == 0
        && request.endpoint == MICROS_ENDPOINT_NONE
    );
    return true;
}

static bool test_exit_decodes(void)
{
    struct micros_pm_control_request request;
    struct micros_syscall_arguments arguments = {
        .a0 = MICROS_PM_CONTROL_EXIT_BEGIN,
        .a1 = UINT32_C(0x00123004),
        .a2 = MICROS_USER_VIRTUAL_BASE + 8,
        .a3 = MICROS_PM_EXIT_BEGIN_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };

    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_EXIT_BEGIN
        && request.endpoint == arguments.a1
        && request.output_address == arguments.a2
        && request.transaction == 0
        && request.load_token == 0
        && request.mapping_generation == 0
        && request.prepared_token == 0
    );
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_EXIT_DETACH,
        .a1 = UINT64_C(0x50),
        .a2 = UINT32_C(0x00123004),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_EXIT_DETACH
        && request.transaction == arguments.a1
        && request.endpoint == arguments.a2
        && request.output_address == 0
        && request.load_token == 0
        && request.mapping_generation == 0
        && request.prepared_token == 0
    );
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS,
        .a1 = UINT64_C(0x50),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request)
            == MICROS_SYSCALL_ABI_OK
        && request.command
            == MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS
        && request.transaction == arguments.a1
        && request.endpoint == MICROS_ENDPOINT_NONE
        && request.output_address == 0
        && request.load_token == 0
        && request.mapping_generation == 0
        && request.prepared_token == 0
    );
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_EXEC_BEGIN,
        .a1 = UINT32_C(0x00123004),
        .a2 = UINT64_C(0x60),
        .a3 = UINT64_C(0x61),
        .a4 = UINT64_C(0x62),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_EXEC_BEGIN
        && request.endpoint == arguments.a1
        && request.transaction == arguments.a2
        && request.load_token == arguments.a3
        && request.mapping_generation == arguments.a4
        && request.output_address == 0
        && request.prepared_token == 0
    );
    arguments.a0 = MICROS_PM_CONTROL_EXEC_FINISH;
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_EXEC_FINISH
        && request.endpoint == arguments.a1
        && request.transaction == arguments.a2
        && request.load_token == arguments.a3
        && request.mapping_generation == arguments.a4
        && request.signal_stop == 0U
    );
    arguments.a5 = 1;
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_EXEC_FINISH
        && request.signal_stop == 1U
    );
    arguments.a5 = 2;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a0 = MICROS_PM_CONTROL_EXEC_BEGIN;
    arguments.a5 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a0 = MICROS_PM_CONTROL_EXEC_FINISH;
    arguments.a5 = 0;
    arguments.a1 = MICROS_ENDPOINT_NONE;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a1 = UINT32_C(0x00123004);
    arguments.a4 = 0;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* SERVICE_REINCARNATE decode */
    {
        struct micros_syscall_arguments reinc = {
            .a0 = MICROS_PM_CONTROL_SERVICE_REINCARNATE,
            .a1 = UINT32_C(0x00000107),
            .a2 = UINT64_C(0x40001000),
            .a3 = MICROS_PM_REINCARNATE_RESULT_SIZE,
            .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
        };

        EXPECT_TRUE(
            micros_pm_control_decode(&reinc, &request) == MICROS_SYSCALL_ABI_OK
            && request.command == MICROS_PM_CONTROL_SERVICE_REINCARNATE
            && request.endpoint == reinc.a1
            && request.output_address == reinc.a2
        );
        reinc.a3 = 16;
        EXPECT_TRUE(decode_failure_preserves_request(reinc));
    }

    /* PREPARE_FORK decode */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_PREPARE_FORK,
        .a1 = 11,
        .a2 = 22,
        .a3 = 33,
        .a4 = UINT32_C(0x00123004),
        .a5 = 7,
        .a6 = MICROS_USER_VIRTUAL_BASE + 16,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_PREPARE_FORK
        && request.transaction == 11
        && request.load_token == 22
        && request.mapping_generation == 33
        && request.endpoint == UINT32_C(0x00123004)
        && request.child_pid == 7
        && request.output_address == MICROS_USER_VIRTUAL_BASE + 16
    );
    arguments.a5 = 0;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a5 = 7;
    arguments.a6 += 4;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a6 -= 4;
    arguments.a4 = MICROS_ENDPOINT_NONE;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a4 = UINT32_C(0x00123004);

    /* SIGNAL_STAGE decode */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SIGNAL_STAGE,
        .a1 = UINT32_C(0x00123004),
        .a2 = (uint64_t)MICROS_SIGUSR1 | ((uint64_t)MICROS_SA_NODEFER << 32),
        .a3 = MICROS_USER_VIRTUAL_BASE + 0x100,
        .a4 = MICROS_USER_VIRTUAL_BASE + 0x200,
        .a5 = MICROS_SIGNAL_BIT(MICROS_SIGUSR2),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SIGNAL_STAGE
        && request.endpoint == UINT32_C(0x00123004)
        && request.signal_signo == MICROS_SIGUSR1
        && request.signal_flags == MICROS_SA_NODEFER
        && request.signal_handler_pc == MICROS_USER_VIRTUAL_BASE + 0x100
        && request.signal_restorer_pc == MICROS_USER_VIRTUAL_BASE + 0x200
        && request.signal_saved_mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR2)
    );
    arguments.a2 = 0;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a2 = MICROS_SIGNAL_MAX + 1U;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    /* Valid realtime signal with si_code, si_pid, si_uid, si_value */
    arguments.a2 = (uint64_t)MICROS_SIGRTMIN
        | ((uint64_t)(uint8_t)(int8_t)MICROS_SI_QUEUE << 8)
        | ((uint64_t)7U << 16)
        | ((uint64_t)MICROS_SA_NODEFER << 32)
        | ((uint64_t)1000U << 40);
    arguments.a6 = UINT64_C(0x1122334455667788);
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.signal_signo == MICROS_SIGRTMIN
        && request.signal_si_code == MICROS_SI_QUEUE
        && request.signal_si_pid == 7U
        && request.signal_si_uid == 1000U
        && request.signal_si_value == UINT64_C(0x1122334455667788)
    );
    /* Invalid si_code rejected */
    arguments.a2 = (uint64_t)MICROS_SIGRTMIN | ((uint64_t)(uint8_t)(int8_t)(-9) << 8);
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a6 = 0;
    arguments.a2 = MICROS_SIGUSR1;
    arguments.a3 += 1;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a3 -= 1;
    arguments.a5 = UINT64_C(1) << 63;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* SIGNAL_RETURN decode */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SIGNAL_RETURN,
        .a1 = UINT32_C(0x00123004),
        .a2 = MICROS_USER_VIRTUAL_BASE + 0x1000,
        .a3 = MICROS_USER_VIRTUAL_BASE + 16,
        .a4 = MICROS_PM_SIGNAL_RETURN_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SIGNAL_RETURN
        && request.endpoint == UINT32_C(0x00123004)
        && request.signal_frame_sp == MICROS_USER_VIRTUAL_BASE + 0x1000
        && request.output_address == MICROS_USER_VIRTUAL_BASE + 16
    );
    arguments.a2 += 8;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a2 -= 8;
    arguments.a4 = 16;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* SIGNAL_STOP decode */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SIGNAL_STOP,
        .a1 = UINT32_C(0x00123004),
        .a2 = 1,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SIGNAL_STOP
        && request.endpoint == UINT32_C(0x00123004)
        && request.signal_stop == 1
    );
    arguments.a2 = 2;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* KILL_BEGIN decode */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_KILL_BEGIN,
        .a1 = UINT32_C(0x00123004),
        .a2 = MICROS_USER_VIRTUAL_BASE + 16,
        .a3 = MICROS_PM_EXIT_BEGIN_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_KILL_BEGIN
        && request.endpoint == UINT32_C(0x00123004)
        && request.output_address == MICROS_USER_VIRTUAL_BASE + 16
    );
    /* CLOCK_READ decode (both endpoint == 0 and canonical endpoint). */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_CLOCK_READ,
        .a1 = 0,
        .a2 = MICROS_USER_VIRTUAL_BASE + 16,
        .a3 = MICROS_PM_CLOCK_INFO_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_CLOCK_READ
        && request.endpoint == 0
        && request.output_address == MICROS_USER_VIRTUAL_BASE + 16
    );
    arguments.a1 = UINT32_C(0x00123004);
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.endpoint == UINT32_C(0x00123004)
    );
    arguments.a1 = MICROS_ENDPOINT_NONE;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* TIMER_ARM decode (arm and disarm) + reject non-zero trailing args. */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_TIMER_ARM,
        .a1 = UINT64_C(50000000),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TIMER_ARM
        && request.timer_deadline_ns == UINT64_C(50000000)
    );
    arguments.a1 = 0;
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.timer_deadline_ns == 0
    );
    arguments.a2 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    /* SET_PRIORITY decode: accepts application band [9..15], rejects server priorities and bad args. */
    arguments = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SET_PRIORITY,
        .a1 = UINT32_C(0x00123004),
        .a2 = 13,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&arguments, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SET_PRIORITY
        && request.endpoint == UINT32_C(0x00123004)
        && request.priority == 13
    );
    arguments.a2 = 8;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a2 = 16;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a2 = 9;
    arguments.a1 = MICROS_ENDPOINT_NONE;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a1 = UINT32_C(0x00123004);
    arguments.a3 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));

    arguments = (struct micros_syscall_arguments){
        .a0 = 19,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    return true;
}

static bool test_reserve_decode_rejections(void)
{
    struct micros_syscall_arguments arguments = {
        .a0 = MICROS_PM_CONTROL_RESERVE,
        .a1 = MICROS_USER_VIRTUAL_BASE + 8,
        .a2 = MICROS_PM_RESERVATION_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    size_t index;

    ++arguments.a1;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    --arguments.a1;
    --arguments.a2;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a2 = MICROS_PM_RESERVATION_SIZE;
    for (index = 3; index <= 6; ++index) {
        switch (index) {
        case 3:
            arguments.a3 = 1;
            break;
        case 4:
            arguments.a4 = 1;
            break;
        case 5:
            arguments.a5 = 1;
            break;
        case 6:
            arguments.a6 = 1;
            break;
        default:
            return false;
        }
        EXPECT_TRUE(decode_failure_preserves_request(arguments));
        arguments.a3 = 0;
        arguments.a4 = 0;
        arguments.a5 = 0;
        arguments.a6 = 0;
    }
    arguments.a7 = MICROS_SYSCALL_ABI_VM_HANDOFF;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    return true;
}

static bool test_abort_decode_rejections(void)
{
    struct micros_pm_control_request request;
    struct micros_syscall_arguments arguments = {
        .a0 = MICROS_PM_CONTROL_ABORT_RESERVED,
        .a1 = 1,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    size_t index;

    for (index = 2; index <= 6; ++index) {
        switch (index) {
        case 2:
            arguments.a2 = 1;
            break;
        case 3:
            arguments.a3 = 1;
            break;
        case 4:
            arguments.a4 = 1;
            break;
        case 5:
            arguments.a5 = 1;
            break;
        case 6:
            arguments.a6 = 1;
            break;
        default:
            return false;
        }
        EXPECT_TRUE(decode_failure_preserves_request(arguments));
        arguments.a2 = 0;
        arguments.a3 = 0;
        arguments.a4 = 0;
        arguments.a5 = 0;
        arguments.a6 = 0;
    }
    arguments.a1 = 0;
    EXPECT_TRUE(decode_failure_preserves_request(arguments));
    arguments.a0 = 9;
    arguments.a1 = 1;
    EXPECT_TRUE(
        decode_failure_preserves_request(arguments)
        && micros_pm_control_decode(NULL, &request)
            == MICROS_SYSCALL_ABI_ARGUMENT
        && micros_pm_control_decode(&arguments, NULL)
            == MICROS_SYSCALL_ABI_ARGUMENT
    );
    return true;
}

static bool test_trace_decodes(void)
{
    struct micros_pm_control_request request;
    struct micros_syscall_arguments args = {
        .a0 = MICROS_PM_CONTROL_RUSAGE_READ,
        .a1 = 0x101U,
        .a2 = UINT64_C(0x40008000),
        .a3 = MICROS_PM_RUSAGE_SNAPSHOT_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };

    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_RUSAGE_READ
        && request.endpoint == 0x101U
        && request.output_address == UINT64_C(0x40008000)
    );
    args.a3 = MICROS_PM_RUSAGE_SNAPSHOT_SIZE - 8;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_TRACE_REGS,
        .a1 = 0x101U,
        .a2 = 1,
        .a3 = UINT64_C(0x40008000),
        .a4 = sizeof(struct micros_user_context),
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TRACE_REGS
        && request.trace_write == 1
        && request.output_address == UINT64_C(0x40008000)
    );
    args.a2 = 2;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_TRACE_MEM,
        .a1 = 0x101U,
        .a2 = 0,
        .a3 = UINT64_C(0x40001000),
        .a4 = UINT64_C(0x40009000),
        .a5 = 64,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TRACE_MEM
        && request.trace_write == 0
        && request.trace_address == UINT64_C(0x40001000)
        && request.output_address == UINT64_C(0x40009000)
        && request.trace_length == 64
    );
    args.a2 = MICROS_PM_TRACE_MEM_WRITE_TEXT;
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TRACE_MEM
        && request.trace_write == MICROS_PM_TRACE_MEM_WRITE_TEXT
    );
    args.a2 = MICROS_PM_TRACE_MEM_WRITE_TEXT + 1U;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a2 = 0;
    args.a5 = MICROS_PM_TRACE_MEM_MAX + 1;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_TRACE_SYSCALL,
        .a1 = 0x101U,
        .a2 = 1,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TRACE_SYSCALL
        && request.endpoint == 0x101U
        && request.trace_write == 1U
    );
    args.a2 = 2;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a2 = 0;
    args.a3 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_TRACE_RESUME,
        .a1 = 0x101U,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_TRACE_RESUME
        && request.endpoint == 0x101U
    );
    args.a2 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    /* SHUTDOWN (command 23): POWEROFF / REBOOT / HALT valid, mode 0/4 & nonzero trailing rejected. */
    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SHUTDOWN,
        .a1 = MICROS_PM_SHUTDOWN_POWEROFF,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SHUTDOWN
        && request.shutdown_mode == MICROS_PM_SHUTDOWN_POWEROFF
    );
    args.a1 = MICROS_PM_SHUTDOWN_REBOOT;
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.shutdown_mode == MICROS_PM_SHUTDOWN_REBOOT
    );
    args.a1 = MICROS_PM_SHUTDOWN_HALT;
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.shutdown_mode == MICROS_PM_SHUTDOWN_HALT
    );
    args.a1 = 0;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a1 = 4;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a1 = MICROS_PM_SHUTDOWN_POWEROFF;
    args.a2 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    /* QUERY_LOAD (command 24) & SYSTEM_SNAPSHOT (command 25) */
    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_QUERY_LOAD,
        .a1 = UINT64_C(0x40008000),
        .a2 = MICROS_LOAD_INFO_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_QUERY_LOAD
        && request.output_address == args.a1
        && request.trace_length == MICROS_LOAD_INFO_SIZE
    );
    args.a1 = UINT64_C(0x40008004);
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a1 = UINT64_C(0x40008000);
    args.a2 = MICROS_LOAD_INFO_SIZE - 8;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    args.a2 = MICROS_LOAD_INFO_SIZE;
    args.a3 = 1;
    EXPECT_TRUE(decode_failure_preserves_request(args));

    args = (struct micros_syscall_arguments){
        .a0 = MICROS_PM_CONTROL_SYSTEM_SNAPSHOT,
        .a1 = UINT64_C(0x40009000),
        .a2 = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    EXPECT_TRUE(
        micros_pm_control_decode(&args, &request) == MICROS_SYSCALL_ABI_OK
        && request.command == MICROS_PM_CONTROL_SYSTEM_SNAPSHOT
        && request.output_address == args.a1
        && request.trace_length == MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE
    );
    args.a2 = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE + 8;
    EXPECT_TRUE(decode_failure_preserves_request(args));
    return true;
}

bool test_contract_and_decode(void)
{
    return (
        test_contract_constants()
        && test_reservation_decodes()
        && test_execution_decodes()
        && test_exit_decodes()
        && test_trace_decodes()
        && test_reserve_decode_rejections()
        && test_abort_decode_rejections()
    );
}
