#include "user/commands/commands_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "user/common/text.h"

static struct micros_application_client ps_client;
static struct micros_application_process_snapshot ps_snapshot;
static uint8_t ps_line[80];

static bool ps_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return micros_user_command_arguments_valid(argc, argv, "ps")
        && micros_user_environment_valid(envp, "PATH=/bin")
        && micros_user_runtime_metadata_valid(false);
}

static int ps_write(
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t size
)
{
    enum micros_vfs_result result;

    if (
        micros_application_write_all(
            &ps_client,
            descriptor,
            bytes,
            size,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    return result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

static bool ps_write_error(void)
{
    return ps_write(2, (const uint8_t *)"ps: error\n", 10) == 0;
}

static bool ps_command_valid(
    const struct micros_pm_process_snapshot_record *record
)
{
    size_t index;

    if (
        record->command_length == 0
        || record->command_length
            > MICROS_PM_PROCESS_COMMAND_CAPACITY
    ) {
        return false;
    }
    for (index = 0; index < record->command_length; ++index) {
        if (
            record->command[index] < UINT8_C(0x21)
            || record->command[index] > UINT8_C(0x7e)
        ) {
            return false;
        }
    }
    for (
        index = record->command_length;
        index < MICROS_PM_PROCESS_COMMAND_CAPACITY;
        ++index
    ) {
        if (record->command[index] != 0) {
            return false;
        }
    }
    return true;
}

static bool ps_parent_exists(
    size_t index,
    uint64_t parent_pid
)
{
    size_t low = 0;
    size_t high = index;

    while (low < high) {
        size_t mid = low + (high - low) / 2;
        uint64_t pid = ps_snapshot.records[mid].pid;

        if (pid == parent_pid) {
            return true;
        }
        if (pid < parent_pid) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return false;
}

static bool ps_snapshot_valid(void)
{
    size_t index;

    if (
        ps_snapshot.record_count == 0
        || ps_snapshot.record_count
            > MICROS_PM_PROCESS_RECORD_CAPACITY
        || ps_snapshot.reserved != 0
    ) {
        return false;
    }
    for (index = 0; index < ps_snapshot.record_count; ++index) {
        const struct micros_pm_process_snapshot_record *record =
            &ps_snapshot.records[index];

        if (
            record->version != MICROS_PM_PROCESS_RECORD_VERSION
            || record->size != MICROS_PM_PROCESS_RECORD_SIZE
            || (
                record->state
                    != MICROS_PM_PROCESS_PUBLIC_RUNNING
                && record->state
                    != MICROS_PM_PROCESS_PUBLIC_ZOMBIE
                && record->state
                    != MICROS_PM_PROCESS_PUBLIC_STOPPED
            )
            || (record->flags & ~MICROS_PM_PROCESS_FLAG_REAPER) != 0
            || record->pid == 0
            || record->reserved != 0
            || !ps_command_valid(record)
            || (
                index != 0
                && record->pid
                    <= ps_snapshot.records[index - 1].pid
            )
        ) {
            return false;
        }
        if (index == 0) {
            if (
                record->pid != 1
                || record->parent_pid != 0
                || record->state
                    != MICROS_PM_PROCESS_PUBLIC_RUNNING
                || record->flags
                    != MICROS_PM_PROCESS_FLAG_REAPER
            ) {
                return false;
            }
        } else if (
            record->flags != 0
            || record->parent_pid == 0
            || record->parent_pid == record->pid
            || !ps_parent_exists(index, record->parent_pid)
        ) {
            return false;
        }
    }
    return true;
}

static int ps_write_record(
    const struct micros_pm_process_snapshot_record *record
)
{
    const char *state =
        record->state == MICROS_PM_PROCESS_PUBLIC_RUNNING
            ? "RUN"
            : (record->state == MICROS_PM_PROCESS_PUBLIC_STOPPED ? "STOP" : "ZOMBIE");
    size_t length = 0;

    if (
        !micros_text_append_u64(
            ps_line,
            sizeof(ps_line),
            &length,
            record->pid
        )
        || !micros_text_append_string(
            ps_line,
            sizeof(ps_line),
            &length,
            " "
        )
        || !micros_text_append_u64(
            ps_line,
            sizeof(ps_line),
            &length,
            record->parent_pid
        )
        || !micros_text_append_string(
            ps_line,
            sizeof(ps_line),
            &length,
            " "
        )
        || !micros_text_append_string(
            ps_line,
            sizeof(ps_line),
            &length,
            state
        )
        || !micros_text_append_string(
            ps_line,
            sizeof(ps_line),
            &length,
            " "
        )
        || !micros_text_append_bytes(
            ps_line,
            sizeof(ps_line),
            &length,
            record->command,
            record->command_length
        )
        || !micros_text_append_string(
            ps_line,
            sizeof(ps_line),
            &length,
            "\n"
        )
    ) {
        return -1;
    }
    return ps_write(1, ps_line, length);
}

int micros_ps_run(
    int argc,
    char *argv[],
    char *envp[]
)
{
    enum micros_pm_result result;
    int status;
    size_t index;

    if (!ps_startup_valid(argc, argv, envp)) {
        return -1;
    }
    if (argc != 1) {
        return ps_write_error() ? 1 : -1;
    }
    if (
        micros_application_process_list(
            &ps_client,
            &ps_snapshot,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (
        result != MICROS_PM_RESULT_OK
        || !ps_snapshot_valid()
    ) {
        return ps_write_error() ? 1 : -1;
    }
    status = ps_write(1, (const uint8_t *)"PID PPID STATE COMMAND\n", 23);
    if (status != 0) {
        return status;
    }
    for (index = 0; index < ps_snapshot.record_count; ++index) {
        status = ps_write_record(&ps_snapshot.records[index]);
        if (status != 0) {
            return status;
        }
    }
    return 0;
}

#ifndef MICROS_USERLAND_TEST
int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int result = micros_ps_run(argc, argv, envp);

    if (result < 0) {
        __builtin_trap();
    }
    return result;
}
#endif
