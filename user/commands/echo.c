#include "user/commands/commands_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "user/common/text.h"

static struct micros_application_client echo_client;
static uint8_t echo_chunk[256];

static bool echo_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return micros_user_command_arguments_valid(argc, argv, "echo")
        && micros_user_environment_valid(envp, "PATH=/bin")
        && micros_user_runtime_metadata_valid(false);
}

static int echo_flush(size_t *buffered)
{
    enum micros_vfs_result result;

    if (*buffered == 0) {
        return 0;
    }
    if (
        micros_application_write_all(
            &echo_client,
            1,
            echo_chunk,
            *buffered,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    *buffered = 0;
    return result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

static int echo_emit_bytes(
    size_t *buffered,
    const uint8_t *bytes,
    size_t count
)
{
    size_t offset = 0;

    while (offset < count) {
        size_t space = sizeof(echo_chunk) - *buffered;
        size_t take = count - offset;
        size_t index;

        if (take > space) {
            take = space;
        }
        for (index = 0; index < take; ++index) {
            echo_chunk[*buffered + index] = bytes[offset + index];
        }
        *buffered += take;
        offset += take;
        if (*buffered == sizeof(echo_chunk)) {
            int status = echo_flush(buffered);

            if (status != 0) {
                return status;
            }
        }
    }
    return 0;
}

int micros_echo_run(
    int argc,
    char *argv[],
    char *envp[]
)
{
    size_t buffered = 0;
    int first = 1;
    int index;
    bool newline = true;

    if (!echo_startup_valid(argc, argv, envp)) {
        return -1;
    }
    if (argc > 1 && micros_text_equal(argv[1], "-n")) {
        first = 2;
        newline = false;
    }
    for (index = first; index < argc; ++index) {
        size_t length;
        int status;

        if (
            !micros_text_length(
                argv[index],
                MICROS_SPAWN_STRING_SIZE_MAX,
                &length
            )
        ) {
            return -1;
        }
        if (index != first) {
            status = echo_emit_bytes(
                &buffered,
                (const uint8_t *)" ",
                1
            );
            if (status != 0) {
                return status;
            }
        }
        status = echo_emit_bytes(
            &buffered,
            (const uint8_t *)argv[index],
            length
        );
        if (status != 0) {
            return status;
        }
    }
    if (newline) {
        int status = echo_emit_bytes(
            &buffered,
            (const uint8_t *)"\n",
            1
        );

        if (status != 0) {
            return status;
        }
    }
    return echo_flush(&buffered);
}

#ifndef MICROS_USERLAND_TEST
int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int result = micros_echo_run(argc, argv, envp);

    if (result < 0) {
        __builtin_trap();
    }
    return result;
}
#endif
