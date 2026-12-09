#include "user/commands/commands_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "user/common/text.h"

static struct micros_application_client ps_client;
static union {
    struct micros_application_process_snapshot pm;
    struct micros_application_system_process_snapshot sys;
} ps_snap;
static uint8_t ps_line[256];

enum ps_column {
    PS_COL_PID = 1,
    PS_COL_PPID,
    PS_COL_PGID,
    PS_COL_UID,
    PS_COL_PRI,
    PS_COL_RSS,
    PS_COL_TIME,
    PS_COL_STAT,
    PS_COL_STATE,
    PS_COL_COMM,
};

enum {
    PS_MAX_COLUMNS = 10,
};

struct ps_options {
    bool use_system;
    bool include_services;
    bool full_format;
    bool long_format;
    bool filter_pid;
    uint32_t target_pid;
    size_t col_count;
    enum ps_column cols[PS_MAX_COLUMNS];
};

static bool ps_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return micros_user_command_arguments_valid(argc, argv, "ps")
        && envp != NULL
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
        uint64_t pid = ps_snap.pm.records[mid].pid;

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
        ps_snap.pm.record_count == 0
        || ps_snap.pm.record_count
            > MICROS_PM_PROCESS_RECORD_CAPACITY
        || ps_snap.pm.reserved != 0
    ) {
        return false;
    }
    for (index = 0; index < ps_snap.pm.record_count; ++index) {
        const struct micros_pm_process_snapshot_record *record =
            &ps_snap.pm.records[index];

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
                    <= ps_snap.pm.records[index - 1].pid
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

static bool ps_str_eq_len(const char *s, size_t len, const char *lit)
{
    size_t i = 0;

    while (i < len && lit[i] != '\0') {
        if (s[i] != lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len && lit[i] == '\0';
}

static bool ps_parse_u32(const char *s, uint32_t *out)
{
    uint64_t val = 0;
    size_t i = 0;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    while (s[i] != '\0') {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        val = val * 10U + (uint64_t)(s[i] - '0');
        if (val > UINT32_MAX) {
            return false;
        }
        ++i;
    }
    *out = (uint32_t)val;
    return true;
}

static bool ps_parse_format(const char *spec, struct ps_options *opts)
{
    const char *p = spec;
    size_t start_cols = opts->col_count;

    if (spec == NULL || spec[0] == '\0') {
        return false;
    }
    while (*p != '\0') {
        const char *start;
        size_t len;
        enum ps_column col;

        while (*p == ',' || *p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        start = p;
        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') {
            ++p;
        }
        len = (size_t)(p - start);
        if (opts->col_count >= PS_MAX_COLUMNS) {
            return false;
        }
        if (ps_str_eq_len(start, len, "pid")) {
            col = PS_COL_PID;
        } else if (ps_str_eq_len(start, len, "ppid")) {
            col = PS_COL_PPID;
        } else if (ps_str_eq_len(start, len, "pgid")) {
            col = PS_COL_PGID;
        } else if (ps_str_eq_len(start, len, "uid")) {
            col = PS_COL_UID;
        } else if (ps_str_eq_len(start, len, "pri")) {
            col = PS_COL_PRI;
        } else if (ps_str_eq_len(start, len, "rss")) {
            col = PS_COL_RSS;
        } else if (ps_str_eq_len(start, len, "time")) {
            col = PS_COL_TIME;
        } else if (ps_str_eq_len(start, len, "stat")) {
            col = PS_COL_STAT;
        } else if (ps_str_eq_len(start, len, "state")) {
            col = PS_COL_STATE;
        } else if (ps_str_eq_len(start, len, "comm") || ps_str_eq_len(start, len, "args")) {
            col = PS_COL_COMM;
        } else {
            return false;
        }
        opts->cols[opts->col_count++] = col;
    }
    return opts->col_count > start_cols;
}

static bool ps_parse_options(int argc, char *argv[], struct ps_options *opts)
{
    opts->use_system = false;
    opts->include_services = false;
    opts->full_format = false;
    opts->long_format = false;
    opts->filter_pid = false;
    opts->target_pid = 0;
    opts->col_count = 0;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];

        if (arg == NULL || arg[0] != '-' || arg[1] == '\0') {
            return false;
        }
        for (size_t k = 1; arg[k] != '\0'; ++k) {
            char c = arg[k];

            if (c == 'e' || c == 'A') {
                opts->use_system = true;
                opts->include_services = true;
            } else if (c == 'a') {
                opts->use_system = true;
            } else if (c == 'f') {
                opts->use_system = true;
                opts->full_format = true;
            } else if (c == 'l') {
                opts->use_system = true;
                opts->long_format = true;
            } else if (c == 'p') {
                const char *val = arg[k + 1] != '\0' ? &arg[k + 1] : NULL;

                if (val == NULL) {
                    if (i + 1 >= argc) {
                        return false;
                    }
                    val = argv[++i];
                }
                if (!ps_parse_u32(val, &opts->target_pid)) {
                    return false;
                }
                opts->use_system = true;
                opts->filter_pid = true;
                break;
            } else if (c == 'o') {
                const char *val = arg[k + 1] != '\0' ? &arg[k + 1] : NULL;

                if (val == NULL) {
                    if (i + 1 >= argc) {
                        return false;
                    }
                    val = argv[++i];
                }
                if (!ps_parse_format(val, opts)) {
                    return false;
                }
                opts->use_system = true;
                break;
            } else {
                return false;
            }
        }
    }
    if (opts->col_count == 0) {
        if (opts->long_format) {
            opts->cols[0] = PS_COL_UID;
            opts->cols[1] = PS_COL_PID;
            opts->cols[2] = PS_COL_PPID;
            opts->cols[3] = PS_COL_PGID;
            opts->cols[4] = PS_COL_PRI;
            opts->cols[5] = PS_COL_RSS;
            opts->cols[6] = PS_COL_TIME;
            opts->cols[7] = PS_COL_STAT;
            opts->cols[8] = PS_COL_COMM;
            opts->col_count = 9;
        } else if (opts->full_format) {
            opts->cols[0] = PS_COL_UID;
            opts->cols[1] = PS_COL_PID;
            opts->cols[2] = PS_COL_PPID;
            opts->cols[3] = PS_COL_PGID;
            opts->cols[4] = PS_COL_PRI;
            opts->cols[5] = PS_COL_TIME;
            opts->cols[6] = PS_COL_STAT;
            opts->cols[7] = PS_COL_COMM;
            opts->col_count = 8;
        } else {
            opts->cols[0] = PS_COL_PID;
            opts->cols[1] = PS_COL_PPID;
            opts->cols[2] = PS_COL_STATE;
            opts->cols[3] = PS_COL_COMM;
            opts->col_count = 4;
        }
    }
    return true;
}

static bool ps_system_snapshot_valid(void)
{
    if (
        ps_snap.sys.record_count == 0
        || ps_snap.sys.record_count > MICROS_PM_PROCESS_RECORD_CAPACITY
        || ps_snap.sys.reserved != 0
    ) {
        return false;
    }
    for (size_t i = 0; i < ps_snap.sys.record_count; ++i) {
        const struct micros_pm_system_snapshot_record *rec = &ps_snap.sys.records[i];

        if (
            rec->version != MICROS_PM_SYSTEM_RECORD_VERSION
            || rec->size != MICROS_PM_SYSTEM_RECORD_SIZE
            || rec->command_length == 0
            || rec->command_length > MICROS_PM_SYSTEM_COMMAND_CAPACITY
        ) {
            return false;
        }
    }
    return true;
}

static const char *ps_col_header(enum ps_column col)
{
    switch (col) {
    case PS_COL_PID: return "PID";
    case PS_COL_PPID: return "PPID";
    case PS_COL_PGID: return "PGID";
    case PS_COL_UID: return "UID";
    case PS_COL_PRI: return "PRI";
    case PS_COL_RSS: return "RSS";
    case PS_COL_TIME: return "TIME";
    case PS_COL_STAT: return "STAT";
    case PS_COL_STATE: return "STATE";
    case PS_COL_COMM: return "COMMAND";
    }
    return "";
}

static bool ps_append_time(uint8_t *buf, size_t cap, size_t *len, uint32_t cpu_ms)
{
    uint32_t secs = cpu_ms / 1000U;
    uint32_t mins = secs / 60U;
    uint32_t rem_s = secs % 60U;

    if (
        !micros_text_append_u64(buf, cap, len, mins)
        || !micros_text_append_string(buf, cap, len, ":")
    ) {
        return false;
    }
    if (rem_s < 10U && !micros_text_append_string(buf, cap, len, "0")) {
        return false;
    }
    return micros_text_append_u64(buf, cap, len, rem_s);
}

static int ps_write_system_header(const struct ps_options *opts)
{
    size_t length = 0;

    for (size_t i = 0; i < opts->col_count; ++i) {
        if (i > 0 && !micros_text_append_string(ps_line, sizeof(ps_line), &length, " ")) {
            return -1;
        }
        if (!micros_text_append_string(ps_line, sizeof(ps_line), &length, ps_col_header(opts->cols[i]))) {
            return -1;
        }
    }
    if (!micros_text_append_string(ps_line, sizeof(ps_line), &length, "\n")) {
        return -1;
    }
    return ps_write(1, ps_line, length);
}

static int ps_write_system_record(
    const struct ps_options *opts,
    const struct micros_pm_system_snapshot_record *rec
)
{
    size_t length = 0;
    bool is_svc = (rec->flags & MICROS_PM_PROCESS_FLAG_SERVICE) != 0;

    for (size_t i = 0; i < opts->col_count; ++i) {
        if (i > 0 && !micros_text_append_string(ps_line, sizeof(ps_line), &length, " ")) {
            return -1;
        }
        switch (opts->cols[i]) {
        case PS_COL_PID:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->pid)) return -1;
            break;
        case PS_COL_PPID:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->ppid)) return -1;
            break;
        case PS_COL_PGID:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->pgid)) return -1;
            break;
        case PS_COL_UID:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->uid)) return -1;
            break;
        case PS_COL_PRI:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->priority)) return -1;
            break;
        case PS_COL_RSS:
            if (!micros_text_append_u64(ps_line, sizeof(ps_line), &length, rec->rss_kib)) return -1;
            break;
        case PS_COL_TIME:
            if (!ps_append_time(ps_line, sizeof(ps_line), &length, rec->cpu_ms)) return -1;
            break;
        case PS_COL_STAT: {
            const char *st =
                rec->state == MICROS_PM_PROCESS_PUBLIC_ZOMBIE ? "Z"
                : (rec->state == MICROS_PM_PROCESS_PUBLIC_STOPPED ? "T"
                : (rec->state == MICROS_PM_PROCESS_PUBLIC_SLEEPING ? "S" : "R"));
            if (!micros_text_append_string(ps_line, sizeof(ps_line), &length, st)) return -1;
            if (is_svc && !micros_text_append_string(ps_line, sizeof(ps_line), &length, "K")) return -1;
            if ((rec->flags & MICROS_PM_PROCESS_FLAG_TTY) != 0
                && !micros_text_append_string(ps_line, sizeof(ps_line), &length, "+")) return -1;
            break;
        }
        case PS_COL_STATE: {
            const char *st = is_svc ? "SVC"
                : (rec->state == MICROS_PM_PROCESS_PUBLIC_ZOMBIE ? "ZOMBIE"
                : (rec->state == MICROS_PM_PROCESS_PUBLIC_STOPPED ? "STOP"
                : (rec->state == MICROS_PM_PROCESS_PUBLIC_SLEEPING ? "SLEEP" : "RUN")));
            if (!micros_text_append_string(ps_line, sizeof(ps_line), &length, st)) return -1;
            break;
        }
        case PS_COL_COMM:
            if (is_svc && !micros_text_append_string(ps_line, sizeof(ps_line), &length, "[")) {
                return -1;
            }
            if (
                !micros_text_append_bytes(
                    ps_line, sizeof(ps_line), &length, rec->command, rec->command_length
                )
            ) {
                return -1;
            }
            if (is_svc && !micros_text_append_string(ps_line, sizeof(ps_line), &length, "]")) {
                return -1;
            }
            break;
        }
    }
    if (!micros_text_append_string(ps_line, sizeof(ps_line), &length, "\n")) {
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
    if (argc == 1) {
        if (
            micros_application_process_list(
                &ps_client,
                &ps_snap.pm,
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
        for (index = 0; index < ps_snap.pm.record_count; ++index) {
            status = ps_write_record(&ps_snap.pm.records[index]);
            if (status != 0) {
                return status;
            }
        }
        return 0;
    }

    {
        struct ps_options opts;

        if (!ps_parse_options(argc, argv, &opts)) {
            return ps_write_error() ? 1 : -1;
        }
        if (
            micros_application_system_process_list(
                &ps_client,
                &ps_snap.sys,
                &result
            ) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return -1;
        }
        if (result != MICROS_PM_RESULT_OK || !ps_system_snapshot_valid()) {
            return ps_write_error() ? 1 : -1;
        }
        status = ps_write_system_header(&opts);
        if (status != 0) {
            return status;
        }
        for (index = 0; index < ps_snap.sys.record_count; ++index) {
            const struct micros_pm_system_snapshot_record *rec = &ps_snap.sys.records[index];
            bool is_svc = (rec->flags & MICROS_PM_PROCESS_FLAG_SERVICE) != 0;

            if (is_svc && !opts.include_services) {
                continue;
            }
            if (opts.filter_pid && (is_svc || rec->pid != opts.target_pid)) {
                continue;
            }
            status = ps_write_system_record(&opts, rec);
            if (status != 0) {
                return status;
            }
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
