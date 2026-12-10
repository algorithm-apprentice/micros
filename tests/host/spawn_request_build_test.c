#include "tests/host/spawn_abi_test_internal.h"

static bool bytes_equal(
    const uint8_t *left,
    const uint8_t *right,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (left[index] != right[index]) {
            return false;
        }
    }
    return true;
}

static bool test_exact_requests(struct spawn_abi_test_context *context)
{
    static const char *const init_arguments[] = {"init"};
    static const char *const init_environment[] = {"PATH=/bin:/sbin"};
    static const char *const shell_arguments[] = {"sh"};
    static const char *const shell_environment[] = {"PATH=/bin"};
    static const struct micros_spawn_descriptor_action shell_actions[] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    struct micros_spawn_request decoded;
    size_t size = 0;

    memset(context->request_bytes, 0xa5, sizeof(context->request_bytes));
    EXPECT_TRUE(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            "/sbin/init",
            init_arguments,
            1,
            init_environment,
            1,
            NULL,
            0,
            &size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK
    );
    EXPECT_TRUE(
        size
            == MICROS_SPAWN_REQUEST_HEADER_SIZE
                + sizeof("/sbin/init")
                + sizeof("init")
                + sizeof("PATH=/bin:/sbin")
        && micros_spawn_request_decode(
            context->request_bytes,
            size,
            &decoded
        ) == MICROS_SPAWN_REQUEST_OK
        && decoded.argument_count == 1
        && decoded.environment_count == 1
        && decoded.descriptor_action_count == 0
    );

    EXPECT_TRUE(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            "/bin/sh",
            shell_arguments,
            1,
            shell_environment,
            1,
            shell_actions,
            3,
            &size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK
        && micros_spawn_request_decode(
            context->request_bytes,
            size,
            &decoded
        ) == MICROS_SPAWN_REQUEST_OK
        && decoded.descriptor_action_count == 3
        && decoded.descriptor_actions[2].source == 2
        && decoded.descriptor_actions[2].destination == 2
    );
    return true;
}

static bool test_failure_atomicity(struct spawn_abi_test_context *context)
{
    static const char *const valid_arguments[] = {"x"};
    static const char *const bad_environment[] = {"PATH"};
    static const struct micros_spawn_descriptor_action duplicate_actions[] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    uint8_t before[MICROS_SPAWN_REQUEST_SIZE_MAX];
    char unterminated[MICROS_SPAWN_STRING_SIZE_MAX];
    size_t size = 77;
    size_t index;

    memset(context->request_bytes, 0x5a, sizeof(context->request_bytes));
    memcpy(before, context->request_bytes, sizeof(before));
    memset(unterminated, 'x', sizeof(unterminated));

#define EXPECT_REJECTED(call, expected) \
    do { \
        EXPECT_TRUE((call) == (expected)); \
        EXPECT_TRUE(size == 77); \
        EXPECT_TRUE(bytes_equal( \
            context->request_bytes, before, sizeof(before) \
        )); \
    } while (false)

    EXPECT_REJECTED(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            "/x",
            valid_arguments,
            0,
            NULL,
            0,
            NULL,
            0,
            &size
        ),
        MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT
    );
    EXPECT_REJECTED(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            unterminated,
            valid_arguments,
            1,
            NULL,
            0,
            NULL,
            0,
            &size
        ),
        MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT
    );
    EXPECT_REJECTED(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            "/x",
            valid_arguments,
            1,
            bad_environment,
            1,
            NULL,
            0,
            &size
        ),
        MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT
    );
    EXPECT_REJECTED(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            "/x",
            valid_arguments,
            1,
            NULL,
            0,
            duplicate_actions,
            2,
            &size
        ),
        MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT
    );
    EXPECT_REJECTED(
        micros_spawn_request_build(
            context->request_bytes,
            MICROS_SPAWN_REQUEST_HEADER_SIZE,
            "/x",
            valid_arguments,
            1,
            NULL,
            0,
            NULL,
            0,
            &size
        ),
        MICROS_SPAWN_REQUEST_BUILD_ERROR_TOO_BIG
    );

    for (index = 0; index < sizeof(unterminated); ++index) {
        unterminated[index] = index + 1 == sizeof(unterminated) ? '\0' : 'x';
    }
    EXPECT_TRUE(
        micros_spawn_request_build(
            context->request_bytes,
            sizeof(context->request_bytes),
            unterminated,
            valid_arguments,
            1,
            NULL,
            0,
            NULL,
            0,
            &size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK
        && size
            == MICROS_SPAWN_REQUEST_HEADER_SIZE
                + MICROS_SPAWN_STRING_SIZE_MAX
                + sizeof("x")
    );

    /* Regression: overlapping input/output buffers are rejected without mutation */
    {
        uint8_t overlap_buffer[1024];
        const char *overlap_arguments[1];

        memset(overlap_buffer, 0x55, sizeof(overlap_buffer));
        memcpy(overlap_buffer + 64, "/bin/echo", sizeof("/bin/echo"));
        overlap_arguments[0] = (const char *)(overlap_buffer + 64);
        EXPECT_TRUE(
            micros_spawn_request_build(
                overlap_buffer,
                sizeof(overlap_buffer),
                (const char *)(overlap_buffer + 64),
                overlap_arguments,
                1,
                NULL,
                0,
                NULL,
                0,
                &size
            ) == MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT
            && memcmp(overlap_buffer + 64, "/bin/echo", sizeof("/bin/echo")) == 0
        );
    }

#undef EXPECT_REJECTED
    return true;
}

bool test_spawn_request_builder(struct spawn_abi_test_context *context)
{
    return context != NULL
        && test_exact_requests(context)
        && test_failure_atomicity(context);
}
