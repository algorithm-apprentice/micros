#include "user/commands/commands_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "user/common/text.h"

static struct micros_application_client cat_client;

static bool cat_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return micros_user_command_arguments_valid(argc, argv, "cat")
        && micros_user_environment_valid(envp, "PATH=/bin")
        && micros_user_runtime_metadata_valid(false);
}

static bool cat_write_error(const char *path)
{
    enum micros_vfs_result result;
    size_t path_length;

    if (
        !micros_text_length(
            path,
            MICROS_SPAWN_STRING_SIZE_MAX,
            &path_length
        )
        || micros_application_write_all(
            &cat_client,
            2,
            (const uint8_t *)"cat: ",
            5,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
        || result != MICROS_VFS_RESULT_OK
        || micros_application_write_all(
            &cat_client,
            2,
            (const uint8_t *)path,
            path_length,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
        || result != MICROS_VFS_RESULT_OK
        || micros_application_write_all(
            &cat_client,
            2,
            (const uint8_t *)": error\n",
            8,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    return result == MICROS_VFS_RESULT_OK;
}

static int cat_copy_descriptor(
    uint32_t descriptor,
    const char *display
)
{
    struct micros_application_vfs_result read_result;
    enum micros_vfs_result write_result;

    for (;;) {
        if (
            micros_application_read(
                &cat_client,
                descriptor,
                sizeof(cat_client.page),
                &read_result
            ) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return -1;
        }
        if (read_result.result != MICROS_VFS_RESULT_OK) {
            return cat_write_error(display) ? 1 : -1;
        }
        if (read_result.count == 0) {
            return 0;
        }
        if (
            micros_application_write_all(
                &cat_client,
                1,
                cat_client.page,
                (size_t)read_result.count,
                &write_result
            ) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return -1;
        }
        if (write_result != MICROS_VFS_RESULT_OK) {
            return cat_write_error(display) ? 1 : -1;
        }
    }
}

static int cat_copy_path(const char *path)
{
    struct micros_application_vfs_result open_result;
    struct micros_application_vfs_result close_result;
    int result;

    if (
        micros_application_open(
            &cat_client,
            path,
            MICROS_VFS_OPEN_READ,
            0,
            &open_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (open_result.result != MICROS_VFS_RESULT_OK) {
        return cat_write_error(path) ? 1 : -1;
    }
    result = cat_copy_descriptor(open_result.descriptor, path);
    if (
        micros_application_close(
            open_result.descriptor,
            &close_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (result < 0) {
        return result;
    }
    if (close_result.result != MICROS_VFS_RESULT_OK) {
        return cat_write_error(path) ? 1 : -1;
    }
    return result;
}

int micros_cat_run(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int first = argc == 1 ? 0 : 1;
    int failures = 0;
    int index;

    if (!cat_startup_valid(argc, argv, envp)) {
        return -1;
    }
    for (index = first; index < argc; ++index) {
        const char *operand = argc == 1 ? "-" : argv[index];
        int result = micros_text_equal(operand, "-")
            ? cat_copy_descriptor(0, "-")
            : cat_copy_path(operand);

        if (result < 0) {
            return -1;
        }
        failures += result != 0;
    }
    return failures == 0 ? 0 : 1;
}

#ifndef MICROS_USERLAND_TEST
int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int result = micros_cat_run(argc, argv, envp);

    if (result < 0) {
        __builtin_trap();
    }
    return result;
}
#endif
