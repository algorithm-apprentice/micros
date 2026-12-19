#include "micros/grant_syscall_core.h"
#include "micros/ipc_abi.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool grant_syscall_core_test_run(void);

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

static bool request_matches(
    const struct grant_syscall_request *request,
    uint64_t operation,
    endpoint_t endpoint,
    grant_t grant,
    uint64_t offset,
    uintptr_t local_address,
    size_t length,
    uint32_t permissions
)
{
    return (
        request->operation == operation
        && request->endpoint == endpoint
        && request->grant == grant
        && request->offset == offset
        && request->local_address == local_address
        && request->length == length
        && request->permissions == permissions
    );
}

static bool expect_decode_failure(
    struct syscall_arguments arguments
)
{
    struct grant_syscall_request request;
    struct grant_syscall_request sentinel;

    memset(&sentinel, 0xa5, sizeof(sentinel));
    request = sentinel;
    return (
        grant_syscall_decode(&arguments, &request)
            == SYSCALL_ABI_ARGUMENT
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
}

struct grant_syscall_abi_case {
    struct syscall_arguments arguments;
    struct grant_syscall_request request;
    uint64_t output;
    size_t index;
};

static bool grant_abi_test_numbering(void)
{
    EXPECT_TRUE(
        SYSCALL_ABI_SEND == 1
        && SYSCALL_ABI_RECEIVE == 2
        && SYSCALL_ABI_CALL == 3
        && SYSCALL_ABI_REPLY == 4
        && SYSCALL_ABI_REPLY_RECEIVE == 5
        && SYSCALL_ABI_NOTIFY == 6
        && SYSCALL_ABI_GRANT_CREATE == 7
        && SYSCALL_ABI_GRANT_REVOKE == 8
        && SYSCALL_ABI_GRANT_COPY_FROM == 9
        && SYSCALL_ABI_GRANT_COPY_TO == 10
        && SYSCALL_ABI_GRANT_VALIDATE == 15
        && (int)IPC_ABI_SEND
            == (int)SYSCALL_ABI_SEND
        && (int)IPC_ABI_MESSAGE_FAULT
            == (int)SYSCALL_ABI_MEMORY_FAULT
        && SYSCALL_ABI_OK == 0
        && SYSCALL_ABI_ARGUMENT == -1
        && SYSCALL_ABI_DEAD_ENDPOINT == -2
        && SYSCALL_ABI_UNAUTHORIZED == -3
        && SYSCALL_ABI_STATE == -4
        && SYSCALL_ABI_DEADLOCK == -5
        && SYSCALL_ABI_MEMORY_FAULT == -6
        && SYSCALL_ABI_REPLY_TOKEN == -7
        && SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED == -8
        && SYSCALL_ABI_ENDPOINT_CLOSING == -9
        && SYSCALL_ABI_CAPACITY == -10
        && SYSCALL_ABI_STALE_GRANT == -11
        && SYSCALL_ABI_RANGE == -12
        && (int)IPC_ABI_OK
            == (int)SYSCALL_ABI_OK
        && (int)IPC_ABI_ARGUMENT
            == (int)SYSCALL_ABI_ARGUMENT
        && (int)IPC_ABI_DEAD_ENDPOINT
            == (int)SYSCALL_ABI_DEAD_ENDPOINT
        && (int)IPC_ABI_UNAUTHORIZED
            == (int)SYSCALL_ABI_UNAUTHORIZED
        && (int)IPC_ABI_STATE
            == (int)SYSCALL_ABI_STATE
        && (int)IPC_ABI_DEADLOCK
            == (int)SYSCALL_ABI_DEADLOCK
        && (int)IPC_ABI_REPLY_TOKEN
            == (int)SYSCALL_ABI_REPLY_TOKEN
        && (int)IPC_ABI_REPLY_TOKEN_EXHAUSTED
            == (int)SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED
        && (int)IPC_ABI_ENDPOINT_CLOSING
            == (int)SYSCALL_ABI_ENDPOINT_CLOSING
        && (uint64_t)(GRANT_NONE - 1) <= INT64_MAX
    );
    return true;
}

static bool grant_abi_test_recoverable_mapping(
    struct grant_syscall_abi_case *work,
    enum micros_grant_error error,
    int64_t result
)
{
    work->output = UINT64_C(0xa5a5a5a5a5a5a5a5);
    EXPECT_TRUE(
        grant_abi_map_error(
            error,
            &work->output
        )
        && work->output == (uint64_t)result
    );

    return true;
}

static bool grant_abi_test_fatal_mapping(struct grant_syscall_abi_case *work)
{
    for (
        work->index = GRANT_ERROR_ALREADY_INITIALIZED;
        work->index <= GRANT_ERROR_INVARIANT;
        ++work->index
    ) {
        enum micros_grant_error error =
            (enum micros_grant_error)work->index;
        bool fatal = (
            error == GRANT_ERROR_ALREADY_INITIALIZED
            || error == GRANT_ERROR_NOT_INITIALIZED
            || error == GRANT_ERROR_PHASE
            || error == GRANT_ERROR_INVARIANT
        );

        if (!fatal) {
            continue;
        }
        work->output = UINT64_C(0x5a5a5a5a5a5a5a5a);
        EXPECT_TRUE(
            !grant_abi_map_error(error, &work->output)
            && work->output == UINT64_C(0x5a5a5a5a5a5a5a5a)
        );
    }
    work->output = UINT64_C(0x5a5a5a5a5a5a5a5a);
    EXPECT_TRUE(
        !grant_abi_map_error(
            (enum micros_grant_error)UINT32_C(0x7fffffff),
            &work->output
        )
        && work->output == UINT64_C(0x5a5a5a5a5a5a5a5a)
    );
    EXPECT_TRUE(!grant_abi_map_error(GRANT_OK, NULL));
    return true;
}

static bool grant_abi_test_valid_full_width(struct grant_syscall_abi_case *work)
{
    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x00123001),
        .a1 = UINT64_C(0x0000000040001000),
        .a2 = UINT64_C(0x0000000100000001),
        .a3 = GRANT_PERMISSION_READ
            | GRANT_PERMISSION_WRITE,
        .a7 = SYSCALL_ABI_GRANT_CREATE,
    };
    memset(&work->request, 0, sizeof(work->request));
    EXPECT_TRUE(
        grant_syscall_decode(&work->arguments, &work->request)
            == SYSCALL_ABI_OK
        && request_matches(
            &work->request,
            SYSCALL_ABI_GRANT_CREATE,
            UINT32_C(0x00123001),
            0,
            0,
            UINT64_C(0x0000000040001000),
            UINT64_C(0x0000000100000001),
            GRANT_PERMISSION_READ
                | GRANT_PERMISSION_WRITE
        )
    );

    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x12345678),
        .a7 = SYSCALL_ABI_GRANT_REVOKE,
    };
    EXPECT_TRUE(
        grant_syscall_decode(&work->arguments, &work->request)
            == SYSCALL_ABI_OK
        && request_matches(
            &work->request,
            SYSCALL_ABI_GRANT_REVOKE,
            0,
            UINT32_C(0x12345678),
            0,
            0,
            0,
            0
        )
    );

    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x00123001),
        .a1 = UINT32_C(0x12345678),
        .a2 = UINT64_C(0xfedcba9876543210),
        .a3 = UINT64_C(0x000000007ffff000),
        .a4 = UINT64_C(0x0000000100000001),
        .a7 = SYSCALL_ABI_GRANT_COPY_FROM,
    };
    EXPECT_TRUE(
        grant_syscall_decode(&work->arguments, &work->request)
            == SYSCALL_ABI_OK
        && request_matches(
            &work->request,
            SYSCALL_ABI_GRANT_COPY_FROM,
            UINT32_C(0x00123001),
            UINT32_C(0x12345678),
            UINT64_C(0xfedcba9876543210),
            UINT64_C(0x000000007ffff000),
            UINT64_C(0x0000000100000001),
            0
        )
    );
    work->arguments.a7 = SYSCALL_ABI_GRANT_COPY_TO;
    EXPECT_TRUE(
        grant_syscall_decode(&work->arguments, &work->request)
            == SYSCALL_ABI_OK
        && work->request.operation == SYSCALL_ABI_GRANT_COPY_TO
    );
    return true;
}

static bool grant_abi_test_validate_shapes(struct grant_syscall_abi_case *work)
{
    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x00123001),
        .a1 = UINT32_C(0x12345678),
        .a2 = UINT64_C(0xfedcba9876543210),
        .a3 = UINT64_C(0x0000000100000001),
        .a4 = GRANT_PERMISSION_WRITE,
        .a7 = SYSCALL_ABI_GRANT_VALIDATE,
    };
    EXPECT_TRUE(
        grant_syscall_decode(&work->arguments, &work->request)
            == SYSCALL_ABI_OK
        && request_matches(
            &work->request,
            SYSCALL_ABI_GRANT_VALIDATE,
            UINT32_C(0x00123001),
            UINT32_C(0x12345678),
            UINT64_C(0xfedcba9876543210),
            0,
            UINT64_C(0x0000000100000001),
            GRANT_PERMISSION_WRITE
        )
    );
    work->arguments.a0 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a0 = UINT32_C(0x00123001);
    work->arguments.a1 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a1 = UINT32_C(0x12345678);
    work->arguments.a4 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a4 = GRANT_PERMISSION_WRITE;
    work->arguments.a5 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a5 = 0;
    work->arguments.a6 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));

    work->arguments.a0 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a0 = UINT32_C(0x00123001);
    work->arguments.a1 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a1 = UINT32_C(0x12345678);
    work->arguments.a5 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a5 = 0;
    work->arguments.a6 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    return true;
}

static bool grant_abi_test_create_shapes(struct grant_syscall_abi_case *work)
{
    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x00123001),
        .a1 = UINT64_C(0x0000000040001000),
        .a2 = 1,
        .a3 = UINT64_C(1) << 32,
        .a7 = SYSCALL_ABI_GRANT_CREATE,
    };
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a3 = GRANT_PERMISSION_READ;
    work->arguments.a4 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a4 = 0;
    work->arguments.a5 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a5 = 0;
    work->arguments.a6 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    return true;
}

static bool grant_abi_test_revoke_shapes(struct grant_syscall_abi_case *work)
{
    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x12345678),
        .a7 = SYSCALL_ABI_GRANT_REVOKE,
    };
    for (work->index = 1; work->index <= 6; ++work->index) {
        switch (work->index) {
        case 1:
            work->arguments.a1 = 1;
            break;
        case 2:
            work->arguments.a2 = 1;
            break;
        case 3:
            work->arguments.a3 = 1;
            break;
        case 4:
            work->arguments.a4 = 1;
            break;
        case 5:
            work->arguments.a5 = 1;
            break;
        case 6:
            work->arguments.a6 = 1;
            break;
        default:
            return false;
        }
        EXPECT_TRUE(expect_decode_failure(work->arguments));
        work->arguments.a1 = 0;
        work->arguments.a2 = 0;
        work->arguments.a3 = 0;
        work->arguments.a4 = 0;
        work->arguments.a5 = 0;
        work->arguments.a6 = 0;
    }
    work->arguments.a0 = UINT64_C(1) << 32;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    return true;
}

static bool grant_abi_test_copy_and_null_shapes(struct grant_syscall_abi_case *work)
{
    work->arguments = (struct syscall_arguments){
        .a0 = UINT32_C(0x00123001),
        .a1 = UINT32_C(0x12345678),
        .a2 = UINT64_C(0xfedcba9876543210),
        .a3 = UINT64_C(0x000000007ffff000),
        .a4 = 1,
        .a7 = SYSCALL_ABI_GRANT_COPY_FROM,
    };
    work->arguments.a5 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));
    work->arguments.a5 = 0;
    work->arguments.a6 = 1;
    EXPECT_TRUE(expect_decode_failure(work->arguments));

    work->arguments = (struct syscall_arguments){0};
    EXPECT_TRUE(
        expect_decode_failure(work->arguments)
        && expect_decode_failure(
            (struct syscall_arguments){
                .a7 = UINT64_C(11),
            }
        )
        && grant_syscall_decode(NULL, &work->request)
            == SYSCALL_ABI_ARGUMENT
        && grant_syscall_decode(&work->arguments, NULL)
            == SYSCALL_ABI_ARGUMENT
    );
    return true;
}

bool grant_syscall_core_test_run(void)
{
    static const struct {
        enum micros_grant_error error;
        int64_t result;
    } mappings[] = {
        {GRANT_OK, SYSCALL_ABI_OK},
        {
            GRANT_ERROR_ARGUMENT,
            SYSCALL_ABI_ARGUMENT,
        },
        {
            GRANT_ERROR_CAPACITY,
            SYSCALL_ABI_CAPACITY,
        },
        {
            GRANT_ERROR_STALE_GRANT,
            SYSCALL_ABI_STALE_GRANT,
        },
        {
            GRANT_ERROR_DEAD_ENDPOINT,
            SYSCALL_ABI_DEAD_ENDPOINT,
        },
        {
            GRANT_ERROR_UNAUTHORIZED,
            SYSCALL_ABI_UNAUTHORIZED,
        },
        {GRANT_ERROR_RANGE, SYSCALL_ABI_RANGE},
        {GRANT_ERROR_STATE, SYSCALL_ABI_STATE},
        {
            GRANT_ERROR_FAULT,
            SYSCALL_ABI_MEMORY_FAULT,
        },
    };
    struct grant_syscall_abi_case work;
    work.arguments = (struct syscall_arguments){0};

    if (!grant_abi_test_numbering()) {
        return false;
    }
    for (work.index = 0; work.index < sizeof(mappings) / sizeof(mappings[0]); ++work.index) {
        if (!grant_abi_test_recoverable_mapping(
            &work,
            mappings[work.index].error,
            mappings[work.index].result
        )) {
            return false;
        }
    }
    if (!grant_abi_test_fatal_mapping(&work)) {
        return false;
    }
    if (!grant_abi_test_valid_full_width(&work)) {
        return false;
    }
    if (!grant_abi_test_validate_shapes(&work)) {
        return false;
    }
    if (!grant_abi_test_create_shapes(&work)) {
        return false;
    }
    if (!grant_abi_test_revoke_shapes(&work)) {
        return false;
    }
    return grant_abi_test_copy_and_null_shapes(&work);
}
