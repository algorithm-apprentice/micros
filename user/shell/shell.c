#include "user/shell/shell_internal.h"

#include "micros/application_runtime.h"
#include "micros/spawn.h"
#include "user/common/text.h"

static char shell_line[256];
static char shell_path[MICROS_SPAWN_PATH_SIZE_MAX];
static uint8_t shell_error[288];

static bool shell_write(
    struct micros_application_client *client,
    const uint8_t *bytes,
    size_t size
)
{
    enum micros_vfs_result result;

    return micros_application_write_all(
        client,
        1,
        bytes,
        size,
        &result
    ) == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK;
}

static bool shell_write_literal(
    struct micros_application_client *client,
    const char *text
)
{
    size_t length;

    return micros_text_length(text, sizeof(shell_error), &length)
        && shell_write(
            client,
            (const uint8_t *)text,
            length
        );
}

static bool shell_write_spawn_error(
    struct micros_application_client *client,
    const char *command,
    bool not_found
)
{
    size_t length = 0;

    return micros_text_append_string(
            shell_error,
            sizeof(shell_error),
            &length,
            "sh: "
        )
        && micros_text_append_string(
            shell_error,
            sizeof(shell_error),
            &length,
            command
        )
        && micros_text_append_string(
            shell_error,
            sizeof(shell_error),
            &length,
            not_found ? ": not found\n" : ": failed\n"
        )
        && shell_write(client, shell_error, length);
}

bool micros_shell_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return argc == 1
        && micros_user_command_arguments_valid(argc, argv, "sh")
        && micros_user_environment_valid(envp, "PATH=/bin")
        && micros_user_runtime_metadata_valid(false);
}

static int shell_run_command(
    struct micros_application_client *client,
    const struct micros_shell_command *command
)
{
    static const char *const environment[] = {"PATH=/bin"};
    static const struct micros_spawn_descriptor_action actions[] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    struct micros_application_pm_result spawn_result;
    struct micros_application_pm_result wait_result;
    enum micros_shell_resolve_result resolve;

    if (
        command->argument_count == 1
        && micros_text_equal(command->arguments[0], "exit")
    ) {
        return 1;
    }
    resolve = micros_shell_resolve_path(
        command->arguments[0],
        shell_path
    );
    if (resolve == MICROS_SHELL_RESOLVE_TOO_LONG) {
        return shell_write_literal(
            client,
            "sh: command too long\n"
        ) ? 0 : -1;
    }
    if (resolve != MICROS_SHELL_RESOLVE_OK) {
        return -1;
    }
    if (
        micros_application_spawn(
            client,
            shell_path,
            (const char *const *)command->arguments,
            command->argument_count,
            environment,
            1,
            actions,
            3,
            &spawn_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (spawn_result.result != MICROS_PM_RESULT_OK) {
        return shell_write_spawn_error(
            client,
            command->arguments[0],
            spawn_result.result == MICROS_PM_RESULT_NOT_FOUND
        ) ? 0 : -1;
    }
    if (
        micros_application_wait(
            spawn_result.pid,
            &wait_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || wait_result.result != MICROS_PM_RESULT_OK
        || wait_result.pid != spawn_result.pid
        || wait_result.exit_kind != MICROS_PM_EXIT_NORMAL
    ) {
        return -1;
    }
    return 0;
}

int micros_shell_run(
    struct micros_application_client *client
)
{
    struct micros_application_vfs_result read_result;

    if (
        client == NULL
        || !shell_write_literal(client, "micros shell 0.1.0\n")
    ) {
        return -1;
    }
    for (;;) {
        struct micros_shell_command command;
        enum micros_shell_parse_result parsed;
        int action;

        if (!shell_write_literal(client, "micros$ ")) {
            return -1;
        }
        if (
            micros_application_read(
                client,
                0,
                sizeof(shell_line),
                &read_result
            ) != MICROS_APPLICATION_CLIENT_OK
            || read_result.result != MICROS_VFS_RESULT_OK
            || read_result.count > sizeof(shell_line)
        ) {
            return -1;
        }
        if (read_result.count == 0) {
            return shell_write_literal(client, "\n") ? 0 : -1;
        }
        for (action = 0; action < (int)read_result.count; ++action) {
            shell_line[action] = (char)client->page[action];
        }
        parsed = micros_shell_parse_line(
            shell_line,
            (size_t)read_result.count,
            &command
        );
        if (parsed == MICROS_SHELL_PARSE_EMPTY) {
            continue;
        }
        if (parsed == MICROS_SHELL_PARSE_SYNTAX) {
            if (!shell_write_literal(client, "sh: syntax error\n")) {
                return -1;
            }
            continue;
        }
        action = shell_run_command(client, &command);
        if (action < 0) {
            return -1;
        }
        if (action > 0) {
            return 0;
        }
    }
}

#ifndef MICROS_USERLAND_TEST
static struct micros_application_client shell_client;

int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int result;

    if (!micros_shell_startup_valid(argc, argv, envp)) {
        __builtin_trap();
    }
    result = micros_shell_run(&shell_client);
    if (result < 0) {
        __builtin_trap();
    }
    return result;
}
#endif
