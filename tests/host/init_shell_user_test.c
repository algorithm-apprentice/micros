#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/mfs.h"
#include "micros/ramfs.h"
#include "micros/signal.h"
#include "user/commands/commands_internal.h"
#include "user/init/init_internal.h"
#include "user/shell/shell_internal.h"

enum fake_scenario {
    FAKE_IDLE = 0,
    FAKE_INIT,
    FAKE_SHELL,
    FAKE_CAT,
    FAKE_LS,
    FAKE_PS,
};

struct fake_userland {
    enum fake_scenario scenario;
    enum micros_pm_result spawn_result;
    enum micros_pm_exit_kind wait_kind;
    int32_t wait_exit_code;
    uint32_t orphan_reaps_remaining;
    uint64_t next_pid;
    uint64_t pending_shell_pid;
    uint64_t waited_pid;
    uint32_t spawn_calls;
    uint32_t wait_calls;
    uint32_t open_calls;
    uint32_t close_calls;
    uint32_t read_calls;
    uint32_t getdents_calls;
    size_t directory_size;
    uint32_t baseline_checkpoints;
    uint32_t reaped_checkpoints;
    char spawn_path[256];
    size_t spawn_argument_count;
    char spawn_arguments[8][256];
    const char *input_lines[8];
    size_t input_count;
    size_t input_index;
    uint8_t output[16384];
    size_t output_size;
    uint32_t last_write_descriptor;
    bool fail_stdout_write;
    bool rc_present;
    uint32_t rc_mode;
    uint32_t rc_uid;
    uint32_t lstat_calls;
    char spawn_history_arg1[4][256];
    struct micros_application_process_snapshot snapshot;
    struct micros_application_system_process_snapshot sys_snapshot;
};

micros_endpoint_t micros_application_pm_endpoint = UINT32_C(0x00001002);
micros_endpoint_t micros_application_vfs_endpoint = UINT32_C(0x00001005);
micros_endpoint_t micros_application_vm_endpoint = UINT32_C(0x00001001);
uint64_t micros_application_pid = 1;
uint64_t micros_application_page_size = 4096;

static struct fake_userland fake;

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

static void fake_reset(enum fake_scenario scenario)
{
    memset(&fake, 0, sizeof(fake));
    micros_init_reset_boot_state();
    fake.scenario = scenario;
    fake.spawn_result = MICROS_PM_RESULT_OK;
    fake.wait_kind = MICROS_PM_EXIT_NORMAL;
    fake.next_pid = 2;
}

void micros_init_checkpoint_baseline(
    struct micros_application_client *client
)
{
    (void)client;
    ++fake.baseline_checkpoints;
}

void micros_init_checkpoint_reaped(
    struct micros_application_client *client
)
{
    (void)client;
    ++fake.reaped_checkpoints;
}

static bool copy_string(
    char destination[256],
    const char *source
)
{
    size_t index;

    for (index = 0; index < 256; ++index) {
        destination[index] = source[index];
        if (source[index] == '\0') {
            return true;
        }
    }
    return false;
}

enum micros_application_client_error micros_application_spawn(
    struct micros_application_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    const struct micros_spawn_descriptor_action *descriptor_actions,
    size_t descriptor_action_count,
    struct micros_application_pm_result *result
)
{
    size_t index;

    (void)client;
    if (
        path == NULL
        || arguments == NULL
        || argument_count == 0
        || argument_count > 8
        || environment_count != 1
        || environment == NULL
        || (strcmp(environment[0], "PATH=/bin") != 0
            && strcmp(environment[0], "PATH=/bin:/sbin") != 0)
        || descriptor_action_count != 3
        || descriptor_actions == NULL
        || result == NULL
        || !copy_string(fake.spawn_path, path)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    for (index = 0; index < 3; ++index) {
        if (
            descriptor_actions[index].source != index
            || descriptor_actions[index].destination != index
            || descriptor_actions[index].operation
                != MICROS_SPAWN_DESCRIPTOR_DUPLICATE
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
    }
    fake.spawn_argument_count = argument_count;
    for (index = 0; index < argument_count; ++index) {
        if (!copy_string(fake.spawn_arguments[index], arguments[index])) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
    }
    if (fake.spawn_calls < 4U) {
        (void)copy_string(
            fake.spawn_history_arg1[fake.spawn_calls],
            argument_count > 1U ? arguments[1] : ""
        );
    }
    ++fake.spawn_calls;
    memset(result, 0, sizeof(*result));
    result->result = fake.spawn_result;
    if (fake.spawn_result == MICROS_PM_RESULT_OK) {
        result->pid = fake.next_pid++;
        if (argument_count == 1U && strcmp(path, "/bin/sh") == 0) {
            fake.pending_shell_pid = result->pid;
        }
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_wait(
    uint64_t pid,
    struct micros_application_pm_result *result
)
{
    if (pid == 0 || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    fake.waited_pid = pid;
    ++fake.wait_calls;
    memset(result, 0, sizeof(*result));
    result->result = MICROS_PM_RESULT_OK;
    result->pid = pid;
    result->exit_kind = fake.wait_kind;
    result->exit_code = fake.wait_exit_code;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_wait_flags(
    uint64_t pid,
    uint32_t flags,
    struct micros_application_pm_result *result
)
{
    if (result == NULL || (flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    memset(result, 0, sizeof(*result));
    if (pid == 0 && flags == MICROS_PM_WAIT_NOHANG) {
        result->result = MICROS_PM_RESULT_NO_CHILD;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    if (pid == 0 && flags == 0) {
        if (fake.pending_shell_pid != 0U) {
            uint64_t sh_pid = fake.pending_shell_pid;

            fake.pending_shell_pid = 0U;
            fake.waited_pid = sh_pid;
            ++fake.wait_calls;
            result->result = MICROS_PM_RESULT_OK;
            result->pid = sh_pid;
            result->exit_kind = fake.wait_kind;
            result->exit_code = fake.wait_exit_code;
            return MICROS_APPLICATION_CLIENT_OK;
        }
        if (fake.orphan_reaps_remaining > 0) {
            --fake.orphan_reaps_remaining;
            ++fake.wait_calls;
            result->result = MICROS_PM_RESULT_OK;
            result->pid = 99;
            result->exit_kind = MICROS_PM_EXIT_NORMAL;
            return MICROS_APPLICATION_CLIENT_OK;
        }
        result->result = MICROS_PM_RESULT_NO_CHILD;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    return micros_application_wait(pid, result);
}

enum micros_application_client_error micros_application_process_list(
    struct micros_application_client *client,
    struct micros_application_process_snapshot *snapshot,
    enum micros_pm_result *result
)
{
    (void)client;
    if (snapshot == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    *snapshot = fake.snapshot;
    *result = MICROS_PM_RESULT_OK;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_system_process_list(
    struct micros_application_client *client,
    struct micros_application_system_process_snapshot *snapshot,
    enum micros_pm_result *result
)
{
    (void)client;
    if (snapshot == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    *snapshot = fake.sys_snapshot;
    *result = MICROS_PM_RESULT_OK;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_lstat(
    struct micros_application_client *client,
    const char *path,
    struct micros_application_vfs_result *result
)
{
    (void)client;
    if (path == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    ++fake.lstat_calls;
    memset(result, 0, sizeof(*result));
    if (strcmp(path, "/etc/rc") == 0 && fake.rc_present) {
        result->result = MICROS_VFS_RESULT_OK;
        result->mode = fake.rc_mode;
        result->uid = fake.rc_uid;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    result->result = MICROS_VFS_RESULT_NOT_FOUND;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_open(
    struct micros_application_client *client,
    const char *path,
    uint32_t flags,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    (void)client;
    (void)mode;
    if (
        path == NULL
        || result == NULL
        || (
            fake.scenario == FAKE_CAT
            && (
                strcmp(path, "/a") != 0
                || flags != MICROS_VFS_OPEN_READ
            )
        )
        || (
            fake.scenario == FAKE_LS
            && (
                strcmp(path, "/bin") != 0
                || flags
                    != (
                        MICROS_VFS_OPEN_READ
                        | MICROS_VFS_OPEN_DIRECTORY
                    )
            )
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    ++fake.open_calls;
    if (fake.scenario == FAKE_LS) {
        fake.getdents_calls = 0;
    }
    memset(result, 0, sizeof(*result));
    result->result = MICROS_VFS_RESULT_OK;
    result->descriptor = 3;
    result->mode = fake.scenario == FAKE_LS
        ? MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555)
        : MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_close(
    uint32_t descriptor,
    struct micros_application_vfs_result *result
)
{
    if (descriptor != 3 || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    ++fake.close_calls;
    memset(result, 0, sizeof(*result));
    result->result = MICROS_VFS_RESULT_OK;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_read(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    const char *bytes;
    size_t length;

    if (client == NULL || result == NULL || count > sizeof(client->page)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (fake.scenario == FAKE_SHELL) {
        if (
            descriptor != 0
            || fake.input_index == fake.input_count
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        bytes = fake.input_lines[fake.input_index++];
    } else if (fake.scenario == FAKE_CAT) {
        if (descriptor != 3 && descriptor != 0) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        bytes = fake.read_calls == 0 ? "abc" : "";
    } else {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    length = strlen(bytes);
    if (length > count) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    memcpy(client->page, bytes, length);
    ++fake.read_calls;
    memset(result, 0, sizeof(*result));
    result->result = MICROS_VFS_RESULT_OK;
    result->count = length;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_write_all(
    struct micros_application_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    enum micros_vfs_result *result
)
{
    (void)client;
    if (
        (descriptor != 1 && descriptor != 2)
        || (count != 0 && bytes == NULL)
        || result == NULL
        || count > sizeof(fake.output) - fake.output_size
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    fake.last_write_descriptor = descriptor;
    if (descriptor == 1 && fake.fail_stdout_write) {
        *result = MICROS_VFS_RESULT_DESCRIPTOR;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    memcpy(&fake.output[fake.output_size], bytes, count);
    fake.output_size += count;
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_APPLICATION_CLIENT_OK;
}

static void fill_directory_record(
    struct micros_vfs_directory_record *record,
    const char *name,
    uint32_t mode
)
{
    size_t length = strlen(name);

    memset(record, 0, sizeof(*record));
    record->size = MICROS_VFS_DIRECTORY_RECORD_SIZE;
    record->mode = mode;
    record->name_length = (uint32_t)length;
    memcpy(record->name, name, length);
}

enum micros_application_client_error micros_application_getdents(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    static const char *const names[] = {"..", "z", ".", "a"};
    size_t index;

    if (
        fake.scenario != FAKE_LS
        || client == NULL
        || descriptor != 3
        || count
            != sizeof(client->page)
                / MICROS_VFS_DIRECTORY_RECORD_SIZE
                * MICROS_VFS_DIRECTORY_RECORD_SIZE
        || count < sizeof(names) / sizeof(names[0])
                * MICROS_VFS_DIRECTORY_RECORD_SIZE
        || result == NULL
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    memset(result, 0, sizeof(*result));
    result->result = MICROS_VFS_RESULT_OK;
    if (fake.directory_size != 0) {
        size_t capacity = count / MICROS_VFS_DIRECTORY_RECORD_SIZE;
        size_t start = fake.getdents_calls++ * capacity;

        for (index = 0; index < capacity && start + index < fake.directory_size; ++index) {
            char name[8];

            (void)snprintf(name, sizeof(name), "%04u", (unsigned)(fake.directory_size - start - index - 1));
            fill_directory_record(
                (struct micros_vfs_directory_record *)(client->page + index * MICROS_VFS_DIRECTORY_RECORD_SIZE),
                name, MICROS_RAMFS_MODE_REGULAR
            );
        }
        result->count = index * MICROS_VFS_DIRECTORY_RECORD_SIZE;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    if (fake.getdents_calls++ != 0) {
        return MICROS_APPLICATION_CLIENT_OK;
    }
    for (index = 0; index < sizeof(names) / sizeof(names[0]); ++index) {
        fill_directory_record(
            (struct micros_vfs_directory_record *)
                &client->page[
                    index * MICROS_VFS_DIRECTORY_RECORD_SIZE
                ],
            names[index],
            index == 1 ? MICROS_VFS_MODE_SYMLINK : MICROS_RAMFS_MODE_REGULAR | UINT32_C(0555)
        );
    }
    result->count = sizeof(names) / sizeof(names[0])
        * MICROS_VFS_DIRECTORY_RECORD_SIZE;
    return MICROS_APPLICATION_CLIENT_OK;
}

static bool output_is(const char *expected)
{
    size_t size = strlen(expected);

    return fake.output_size == size
        && memcmp(fake.output, expected, size) == 0;
}

static bool test_init_policy(void)
{
    struct micros_application_client client;
    char *argv[] = {"init", NULL};
    char *envp[] = {"PATH=/bin:/sbin", NULL};

    fake_reset(FAKE_INIT);
    micros_application_pid = 1;
    EXPECT_TRUE(
        micros_init_startup_valid(1, argv, envp)
        && micros_init_run_session(&client)
        && fake.baseline_checkpoints == 1
        && fake.reaped_checkpoints == 1
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_path, "/bin/sh") == 0
        && fake.wait_calls == 1
        && fake.waited_pid == 2
    );
    fake.wait_kind = MICROS_PM_EXIT_FAULT;
    EXPECT_TRUE(!micros_init_run_session(&client));
    /* SOM-27: shell terminated by SIGTERM/SIGKILL during shutdown reaps orphans cleanly. */
    fake_reset(FAKE_INIT);
    fake.wait_kind = MICROS_PM_EXIT_SIGNALED;
    fake.wait_exit_code = MICROS_SIGTERM;
    fake.orphan_reaps_remaining = 2;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.wait_calls == 3
        && fake.orphan_reaps_remaining == 0
        && fake.reaped_checkpoints == 0
    );
    /* SOM-27: spawn returning BUSY during shutdown reaps orphans cleanly without trapping PID 1. */
    fake_reset(FAKE_INIT);
    fake.spawn_result = MICROS_PM_RESULT_BUSY;
    fake.orphan_reaps_remaining = 1;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.wait_calls == 1
        && fake.orphan_reaps_remaining == 0
        && fake.reaped_checkpoints == 0
    );
    /* ADR-0237: valid root-owned 0755 /etc/rc runs once before /bin/sh, not on second session. */
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755);
    fake.rc_uid = 0U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.lstat_calls == 1
        && fake.spawn_calls == 2
        && strcmp(fake.spawn_history_arg1[0], "/etc/rc") == 0
        && strcmp(fake.spawn_history_arg1[1], "") == 0
        && fake.wait_calls == 2
        && fake.reaped_checkpoints == 1
        && micros_init_run_session(&client)
        && fake.lstat_calls == 1
        && fake.spawn_calls == 3
        && strcmp(fake.spawn_history_arg1[2], "") == 0
    );
    /* ADR-0237: non-root, group/world-writable, symlink, or dir /etc/rc is refused without execution. */
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0777);
    fake.rc_uid = 0U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_history_arg1[0], "") == 0
    );
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0775);
    fake.rc_uid = 0U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_history_arg1[0], "") == 0
    );
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_MFS_MODE_SYMLINK | UINT32_C(0777);
    fake.rc_uid = 0U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_history_arg1[0], "") == 0
    );
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755);
    fake.rc_uid = 1000U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_history_arg1[0], "") == 0
    );
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    fake.rc_uid = 0U;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_history_arg1[0], "") == 0
    );
    /* ADR-0237: /etc/rc exiting non-zero still falls through to spawn interactive /bin/sh. */
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755);
    fake.rc_uid = 0U;
    fake.wait_exit_code = 1;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 2
        && strcmp(fake.spawn_history_arg1[0], "/etc/rc") == 0
        && strcmp(fake.spawn_history_arg1[1], "") == 0
        && fake.reaped_checkpoints == 1
    );
    /* ADR-0237: BUSY or SIGTERM during /etc/rc enters clean shutdown orphan-reap path. */
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755);
    fake.rc_uid = 0U;
    fake.spawn_result = MICROS_PM_RESULT_BUSY;
    fake.orphan_reaps_remaining = 1;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && fake.wait_calls == 1
        && fake.orphan_reaps_remaining == 0
        && fake.reaped_checkpoints == 0
    );
    fake_reset(FAKE_INIT);
    fake.rc_present = true;
    fake.rc_mode = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755);
    fake.rc_uid = 0U;
    fake.wait_kind = MICROS_PM_EXIT_SIGNALED;
    fake.wait_exit_code = MICROS_SIGTERM;
    fake.orphan_reaps_remaining = 1;
    EXPECT_TRUE(
        micros_init_run_session(&client)
        && fake.spawn_calls == 1
        && fake.wait_calls == 2
        && fake.orphan_reaps_remaining == 0
        && fake.reaped_checkpoints == 0
    );
    return true;
}

static bool test_shell_parser(void)
{
    struct micros_shell_command command;
    char line[] = " \techo  hello\t\n";
    char path[256];
    char long_name[252];
    size_t index;

    EXPECT_TRUE(
        micros_shell_parse_line(
            line,
            sizeof(line) - 1,
            &command
        ) == MICROS_SHELL_PARSE_COMMAND
        && command.argument_count == 2
        && strcmp(command.arguments[0], "echo") == 0
        && strcmp(command.arguments[1], "hello") == 0
        && micros_shell_resolve_path("echo", path)
            == MICROS_SHELL_RESOLVE_OK
        && strcmp(path, "/bin/echo") == 0
        && micros_shell_resolve_path("./tool", path)
            == MICROS_SHELL_RESOLVE_OK
        && strcmp(path, "./tool") == 0
    );
    for (index = 0; index < 251; ++index) {
        long_name[index] = 'x';
    }
    long_name[251] = '\0';
    EXPECT_TRUE(
        micros_shell_resolve_path(long_name, path)
            == MICROS_SHELL_RESOLVE_TOO_LONG
    );
    return true;
}

static bool test_shell_loop(void)
{
    struct micros_application_client client;
    char *argv[] = {"sh", NULL};
    char *envp[] = {"PATH=/bin", NULL};

    fake_reset(FAKE_SHELL);
    micros_application_pid = 2;
    fake.input_lines[0] = "echo hi\n";
    fake.input_lines[1] = "exit\n";
    fake.input_count = 2;
    EXPECT_TRUE(
        micros_shell_startup_valid(1, argv, envp)
        && micros_shell_run(&client) == 0
        && fake.spawn_calls == 1
        && strcmp(fake.spawn_path, "/bin/echo") == 0
        && fake.spawn_argument_count == 2
        && strcmp(fake.spawn_arguments[1], "hi") == 0
        && fake.waited_pid == 2
        && output_is(
            "micros shell 0.1.0\n"
            "micros$ "
            "micros$ "
        )
    );

    fake_reset(FAKE_SHELL);
    fake.spawn_result = MICROS_PM_RESULT_NOT_FOUND;
    fake.input_lines[0] = "missing\n";
    fake.input_lines[1] = "exit\n";
    fake.input_count = 2;
    EXPECT_TRUE(
        micros_shell_run(&client) == 0
        && output_is(
            "micros shell 0.1.0\n"
            "micros$ "
            "sh: missing: not found\n"
            "micros$ "
        )
    );
    fake_reset(FAKE_SHELL);
    fake.input_lines[0] = "";
    fake.input_count = 1;
    EXPECT_TRUE(micros_shell_run(&client) == 0 && fake.read_calls == 1 && fake.spawn_calls == 0);
    return true;
}

static bool test_echo(void)
{
    char *argv[] = {"echo", "hello", "micros", NULL};
    char *envp[] = {"PATH=/bin", NULL};

    fake_reset(FAKE_IDLE);
    EXPECT_TRUE(
        micros_echo_run(3, argv, envp) == 0
        && output_is("hello micros\n")
    );
    fake_reset(FAKE_IDLE);
    argv[1] = "-n";
    argv[2] = NULL;
    EXPECT_TRUE(
        micros_echo_run(2, argv, envp) == 0
        && fake.output_size == 0
    );
    /* Regression: explicit path argv[0] = "/bin/echo" */
    fake_reset(FAKE_IDLE);
    {
        char *explicit_argv[] = {"/bin/echo", "explicit", NULL};

        EXPECT_TRUE(
            micros_echo_run(2, explicit_argv, envp) == 0
            && output_is("explicit\n")
        );
    }
    return true;
}

static bool test_cat(void)
{
    char *argv[] = {"cat", "/a", NULL};
    char *envp[] = {"PATH=/bin", NULL};

    fake_reset(FAKE_CAT);
    EXPECT_TRUE(
        micros_cat_run(2, argv, envp) == 0
        && output_is("abc")
        && fake.open_calls == 1
        && fake.close_calls == 1
        && fake.read_calls == 2
    );
    return true;
}

static bool test_ls(void)
{
    static const size_t directory_sizes[] = {65, MICROS_MFS_INODE_CAPACITY - 2, MICROS_MFS_DIRECTORY_SLOTS_MAX - 2};
    char *argv[] = {"ls", "/bin", NULL};
    char *envp[] = {"PATH=/bin", NULL};

    fake_reset(FAKE_LS);
    EXPECT_TRUE(
        micros_ls_run(2, argv, envp) == 0
        && output_is("a\nz\n")
        && fake.close_calls == 1
    );
    for (size_t test = 0; test < sizeof(directory_sizes) / sizeof(directory_sizes[0]); ++test) {
        fake_reset(FAKE_LS);
        fake.directory_size = directory_sizes[test];
        EXPECT_TRUE(micros_ls_run(2, argv, envp) == 0 && fake.close_calls == fake.open_calls);
        EXPECT_TRUE(fake.output_size == fake.directory_size * 5);
        for (size_t index = 0; index < fake.directory_size; ++index) {
            char expected[8];

            (void)snprintf(expected, sizeof(expected), "%04u\n", (unsigned)index);
            EXPECT_TRUE(memcmp(fake.output + index * 5, expected, 5) == 0);
        }
    }
    /* Regression: excess user operands return status 1 on fd 2 (no trap) */
    fake_reset(FAKE_LS);
    {
        char *extra_argv[] = {"/bin/ls", "/bin", "/etc", NULL};

        EXPECT_TRUE(
            micros_ls_run(3, extra_argv, envp) == 1
            && output_is("ls: error\n")
            && fake.last_write_descriptor == 2
        );
    }
    return true;
}

static void fill_process(
    struct micros_pm_process_snapshot_record *record,
    uint32_t state,
    uint32_t flags,
    uint64_t pid,
    uint64_t parent,
    const char *command
)
{
    size_t length = strlen(command);

    memset(record, 0, sizeof(*record));
    record->version = MICROS_PM_PROCESS_RECORD_VERSION;
    record->size = MICROS_PM_PROCESS_RECORD_SIZE;
    record->state = state;
    record->flags = flags;
    record->pid = pid;
    record->parent_pid = parent;
    record->command_length = (uint32_t)length;
    memcpy(record->command, command, length);
}

static bool test_ps(void)
{
    char *argv[] = {"ps", NULL};
    char *envp[] = {"PATH=/bin", NULL};

    fake_reset(FAKE_PS);
    fake.snapshot.record_count = 3;
    fill_process(
        &fake.snapshot.records[0],
        MICROS_PM_PROCESS_PUBLIC_RUNNING,
        MICROS_PM_PROCESS_FLAG_REAPER,
        1,
        0,
        "init"
    );
    fill_process(
        &fake.snapshot.records[1],
        MICROS_PM_PROCESS_PUBLIC_RUNNING,
        0,
        2,
        1,
        "sh"
    );
    fill_process(
        &fake.snapshot.records[2],
        MICROS_PM_PROCESS_PUBLIC_RUNNING,
        0,
        6,
        2,
        "ps"
    );
    EXPECT_TRUE(
        micros_ps_run(1, argv, envp) == 0
        && output_is(
            "PID PPID STATE COMMAND\n"
            "1 0 RUN init\n"
            "2 1 RUN sh\n"
            "6 2 RUN ps\n"
        )
    );
    /* Regression: extra operand -> stderr (fd 2) + exit 1; stdout VFS error -> exit 1 */
    fake_reset(FAKE_PS);
    {
        char *extra_argv[] = {"/bin/ps", "extra", NULL};

        EXPECT_TRUE(
            micros_ps_run(2, extra_argv, envp) == 1
            && output_is("ps: error\n")
            && fake.last_write_descriptor == 2
        );
    }
    fake_reset(FAKE_PS);
    fake.snapshot.record_count = 1;
    fill_process(
        &fake.snapshot.records[0],
        MICROS_PM_PROCESS_PUBLIC_RUNNING,
        MICROS_PM_PROCESS_FLAG_REAPER,
        1,
        0,
        "init"
    );
    fake.fail_stdout_write = true;
    EXPECT_TRUE(micros_ps_run(1, argv, envp) == 1);

    /* SOM-22: system-wide ps -e, ps -ef, ps -p 1 -o pid,ppid,stat,comm */
    fake_reset(FAKE_PS);
    fake.sys_snapshot.record_count = 2;
    fake.sys_snapshot.records[0] = (struct micros_pm_system_snapshot_record){
        .version = MICROS_PM_SYSTEM_RECORD_VERSION,
        .size = MICROS_PM_SYSTEM_RECORD_SIZE,
        .state = MICROS_PM_PROCESS_PUBLIC_SLEEPING,
        .flags = MICROS_PM_PROCESS_FLAG_SERVICE,
        .pid = 0, .ppid = 0, .pgid = 0, .uid = 0, .endpoint = 0x1001,
        .priority = 2, .thread_count = 1, .profile = 2, .command_length = 2,
        .cpu_ms = 5000, .rss_kib = 96, .command = "vm",
    };
    fake.sys_snapshot.records[1] = (struct micros_pm_system_snapshot_record){
        .version = MICROS_PM_SYSTEM_RECORD_VERSION,
        .size = MICROS_PM_SYSTEM_RECORD_SIZE,
        .state = MICROS_PM_PROCESS_PUBLIC_RUNNING,
        .flags = MICROS_PM_PROCESS_FLAG_REAPER | MICROS_PM_PROCESS_FLAG_READY | MICROS_PM_PROCESS_FLAG_TTY,
        .pid = 1, .ppid = 0, .pgid = 1, .uid = 0, .endpoint = 0x1007,
        .priority = 7, .thread_count = 1, .profile = 11, .command_length = 4,
        .cpu_ms = 65000, .rss_kib = 32, .command = "init",
    };
    {
        char *e_argv[] = {"ps", "-e", NULL};
        char *ef_argv[] = {"ps", "-ef", NULL};
        char *o_argv[] = {"ps", "-p", "1", "-o", "pid,ppid,stat,comm", NULL};
        char *bad_argv[] = {"ps", "-Z", NULL};

        EXPECT_TRUE(
            micros_ps_run(2, e_argv, envp) == 0
            && output_is(
                "PID PPID STATE COMMAND\n"
                "0 0 SVC [vm]\n"
                "1 0 RUN init\n"
            )
        );
        fake.output_size = 0;
        EXPECT_TRUE(
            micros_ps_run(2, ef_argv, envp) == 0
            && output_is(
                "UID PID PPID PGID PRI TIME STAT COMMAND\n"
                "0 0 0 0 2 0:05 SK [vm]\n"
                "0 1 0 1 7 1:05 R+ init\n"
            )
        );
        fake.output_size = 0;
        EXPECT_TRUE(
            micros_ps_run(5, o_argv, envp) == 0
            && output_is(
                "PID PPID STAT COMMAND\n"
                "1 0 R+ init\n"
            )
        );
        fake.output_size = 0;
        EXPECT_TRUE(
            micros_ps_run(2, bad_argv, envp) == 1
            && output_is("ps: error\n")
            && fake.last_write_descriptor == 2
        );
        /* Empty separator-only second -o argument must be rejected */
        {
            char *empty_o_argv[] = {"ps", "-o", "pid", "-o", ",,,", NULL};

            fake.output_size = 0;
            EXPECT_TRUE(
                micros_ps_run(5, empty_o_argv, envp) == 1
                && output_is("ps: error\n")
                && fake.last_write_descriptor == 2
            );
        }
        /* Worst-case 10-column -o output with 16-char service name must format cleanly without trapping */
        {
            char *wide_argv[] = {
                "ps", "-e", "-o", "comm,comm,comm,comm,comm,comm,comm,comm,comm,comm", NULL
            };

            fake.sys_snapshot.records[0].command_length = 16;
            memcpy(fake.sys_snapshot.records[0].command, "bootstrap-launch", 16);
            fake.output_size = 0;
            EXPECT_TRUE(
                micros_ps_run(4, wide_argv, envp) == 0
                && strstr((const char *)fake.output, "[bootstrap-launch]") != NULL
            );
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_init_policy()
        || !test_shell_parser()
        || !test_shell_loop()
        || !test_echo()
        || !test_cat()
        || !test_ls()
        || !test_ps()
    ) {
        return 1;
    }
    printf("init and shell userland tests passed\n");
    return 0;
}
