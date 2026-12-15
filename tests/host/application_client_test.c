#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "lib/spawn/spawn_request.h"
#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/container.h"
#include "micros/grant.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"

enum fake_operation {
    FAKE_NONE = 0,
    FAKE_SPAWN,
    FAKE_EXEC_FAIL,
    FAKE_EXEC_BOGUS_OK,
    FAKE_FORK_PARENT,
    FAKE_FORK_CHILD,
    FAKE_FORK_FAIL,
    FAKE_FORK_BOGUS,
    FAKE_WAIT,
    FAKE_WAIT_FLAGS,
    FAKE_KILL,
    FAKE_SIGACTION,
    FAKE_SIGPROCMASK,
    FAKE_SIGSUSPEND,
    FAKE_SIGTIMEDWAIT_OK,
    FAKE_SIGTIMEDWAIT_BAD_SOURCE,
    FAKE_SIGTIMEDWAIT_BAD_TOKEN,
    FAKE_JOB_CONTROL,
    FAKE_CREDENTIALS,
    FAKE_TIMERS,
    FAKE_SOM26,
    FAKE_PROCESS_LIST,
    FAKE_OPEN,
    FAKE_CLOSE,
    FAKE_READ,
    FAKE_WRITE,
    FAKE_GETDENTS,
    FAKE_VM_USER,
    FAKE_CORRUPT_REPLY,
};

struct fake_runtime {
    enum fake_operation operation;
    micros_endpoint_t grantee;
    uintptr_t grant_base;
    size_t grant_length;
    uint32_t grant_permissions;
    micros_grant_t grant;
    bool grant_active;
    bool revoke_fails;
    bool inflate_read_count;
    uint32_t call_count;
    uint32_t inject_memory_faults;
    uint32_t inject_vfs_grant_errors;
    uint8_t expected_write[16];
    size_t expected_write_size;
    size_t expected_write_offset;
    size_t write_limit;
};

micros_endpoint_t micros_application_pm_endpoint = UINT32_C(0x00001002);
micros_endpoint_t micros_application_vfs_endpoint = UINT32_C(0x00001005);
micros_endpoint_t micros_application_vm_endpoint = UINT32_C(0x00001001);
uint64_t micros_application_pid = 1;
uint64_t micros_application_page_size = 4096;

static struct fake_runtime runtime;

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

static void clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static bool bytes_equal(
    const void *left,
    const void *right,
    size_t size
)
{
    const uint8_t *a = left;
    const uint8_t *b = right;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (a[index] != b[index]) {
            return false;
        }
    }
    return true;
}

static void copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    uint8_t *to = destination;
    const uint8_t *from = source;
    size_t index;

    for (index = 0; index < size; ++index) {
        to[index] = from[index];
    }
}

static bool bytes_zero(const void *storage, size_t size)
{
    const uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24;
}

static uint64_t read_u64(const uint8_t *bytes)
{
    return read_u32(bytes)
        | (uint64_t)read_u32(bytes + 4) << 32;
}

static void write_u32(uint8_t *bytes, uint32_t value)
{
    size_t index;

    for (index = 0; index < 4; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static void write_u64(uint8_t *bytes, uint64_t value)
{
    write_u32(bytes, (uint32_t)value);
    write_u32(bytes + 4, (uint32_t)(value >> 32));
}

static void fake_reset(enum fake_operation operation)
{
    clear_bytes(&runtime, sizeof(runtime));
    runtime.operation = operation;
    runtime.grant = 7;
}

micros_runtime_result_t micros_runtime_grant_create(
    micros_endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    micros_grant_t *grant_out
)
{
    if (
        runtime.grant_active
        || grant_out == NULL
        || base == 0
        || length == 0
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    runtime.grantee = grantee;
    runtime.grant_base = base;
    runtime.grant_length = length;
    runtime.grant_permissions = permissions;
    runtime.grant_active = true;
    *grant_out = runtime.grant;
    return MICROS_SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_runtime_grant_revoke(
    micros_grant_t grant
)
{
    if (
        !runtime.grant_active
        || grant != runtime.grant
        || runtime.revoke_fails
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    runtime.grant_active = false;
    return MICROS_SYSCALL_ABI_OK;
}

static void build_pm_result(
    struct micros_ipc_message *message,
    uint32_t request,
    enum micros_pm_result result,
    uint64_t pid,
    enum micros_pm_exit_kind exit_kind,
    int32_t exit_code
)
{
    clear_bytes(message, sizeof(*message));
    message->source = micros_application_pm_endpoint;
    message->type = MICROS_PM_MESSAGE_RESULT;
    write_u32(&message->payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32(&message->payload[4], request);
    write_u32(&message->payload[8], (uint32_t)(int32_t)result);
    write_u64(&message->payload[16], pid);
    write_u32(&message->payload[24], (uint32_t)exit_kind);
    write_u32(&message->payload[28], (uint32_t)exit_code);
}

static void build_vfs_result(
    struct micros_ipc_message *message,
    uint32_t request,
    uint32_t descriptor,
    uint32_t mode,
    uint64_t count,
    uint64_t position
)
{
    clear_bytes(message, sizeof(*message));
    message->source = micros_application_vfs_endpoint;
    message->type = MICROS_VFS_MESSAGE_RESULT;
    write_u32(&message->payload[0], MICROS_VFS_PROTOCOL_VERSION);
    write_u32(&message->payload[4], request);
    write_u32(&message->payload[8], MICROS_VFS_RESULT_OK);
    write_u32(&message->payload[16], descriptor);
    write_u32(&message->payload[20], mode);
    write_u64(&message->payload[24], count);
    write_u64(&message->payload[32], position);
}

static bool fake_spawn(
    struct micros_ipc_message *message
)
{
    struct micros_spawn_request request;

    if (
        message->type != MICROS_PM_MESSAGE_SPAWN
        || runtime.grantee != micros_application_pm_endpoint
        || runtime.grant_permissions != MICROS_GRANT_PERMISSION_READ
        || read_u32(message->payload) != MICROS_PM_PROTOCOL_VERSION
        || read_u32(message->payload + 8) != runtime.grant
        || read_u32(message->payload + 12) != runtime.grant_length
        || micros_spawn_request_decode(
            (const uint8_t *)runtime.grant_base,
            runtime.grant_length,
            &request
        ) != MICROS_SPAWN_REQUEST_OK
        || request.argument_count != 2
        || request.descriptor_action_count != 3
    ) {
        return false;
    }
    build_pm_result(
        message,
        MICROS_PM_MESSAGE_SPAWN,
        MICROS_PM_RESULT_OK,
        9,
        MICROS_PM_EXIT_NONE,
        0
    );
    return true;
}

static bool fake_wait(
    struct micros_ipc_message *message
)
{
    if (
        message->type != MICROS_PM_MESSAGE_WAIT
        || read_u64(message->payload + 8) != 9
    ) {
        return false;
    }
    build_pm_result(
        message,
        MICROS_PM_MESSAGE_WAIT,
        MICROS_PM_RESULT_OK,
        9,
        MICROS_PM_EXIT_NORMAL,
        3
    );
    return true;
}

static bool fake_process_list(
    struct micros_ipc_message *message
)
{
    struct micros_pm_process_snapshot_record *record;

    if (
        message->type != MICROS_PM_MESSAGE_PROCESS_LIST
        || runtime.grantee != micros_application_pm_endpoint
        || runtime.grant_permissions != MICROS_GRANT_PERMISSION_WRITE
        || runtime.grant_length != MICROS_PM_PROCESS_LIST_BUFFER_SIZE
        || read_u32(message->payload + 8) != runtime.grant
        || read_u32(message->payload + 12)
            != MICROS_PM_PROCESS_LIST_BUFFER_SIZE
    ) {
        return false;
    }
    clear_bytes(
        (void *)runtime.grant_base,
        MICROS_PM_PROCESS_LIST_BUFFER_SIZE
    );
    record = (struct micros_pm_process_snapshot_record *)
        runtime.grant_base;
    record->version = MICROS_PM_PROCESS_RECORD_VERSION;
    record->size = MICROS_PM_PROCESS_RECORD_SIZE;
    record->state = MICROS_PM_PROCESS_PUBLIC_RUNNING;
    record->flags = MICROS_PM_PROCESS_FLAG_REAPER;
    record->pid = 1;
    record->command_length = 4;
    record->command[0] = 'i';
    record->command[1] = 'n';
    record->command[2] = 'i';
    record->command[3] = 't';

    clear_bytes(message, sizeof(*message));
    message->source = micros_application_pm_endpoint;
    message->type = MICROS_PM_MESSAGE_RESULT;
    write_u32(&message->payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32(
        &message->payload[4],
        MICROS_PM_MESSAGE_PROCESS_LIST
    );
    write_u32(&message->payload[8], MICROS_PM_RESULT_OK);
    write_u64(&message->payload[16], 1);
    write_u32(
        &message->payload[24],
        MICROS_PM_PROCESS_RECORD_SIZE
    );
    write_u32(
        &message->payload[28],
        MICROS_PM_PROCESS_RECORD_CAPACITY
    );
    return true;
}

static bool fake_open(
    struct micros_ipc_message *message
)
{
    static const char path[] = "/etc/motd";

    if (
        message->type != MICROS_VFS_MESSAGE_OPEN
        || runtime.grantee != micros_application_vfs_endpoint
        || runtime.grant_permissions != MICROS_GRANT_PERMISSION_READ
        || runtime.grant_length != sizeof(path)
        || !bytes_equal(
            (const void *)runtime.grant_base,
            path,
            sizeof(path)
        )
    ) {
        return false;
    }
    build_vfs_result(
        message,
        MICROS_VFS_MESSAGE_OPEN,
        3,
        UINT32_C(0x8000) | UINT32_C(0444),
        0,
        0
    );
    return true;
}

static bool fake_transfer(
    struct micros_ipc_message *message
)
{
    static const uint8_t read_data[] = {'a', 'b', 'c'};
    struct micros_vfs_directory_record *record;

    if (
        runtime.grantee != micros_application_vfs_endpoint
        || read_u32(message->payload + 12) != runtime.grant
        || read_u32(message->payload + 24) != runtime.grant_length
    ) {
        return false;
    }
    if (runtime.operation == FAKE_READ) {
        if (
            message->type != MICROS_VFS_MESSAGE_READ
            || runtime.grant_permissions != MICROS_GRANT_PERMISSION_WRITE
            || runtime.grant_length < sizeof(read_data)
        ) {
            return false;
        }
        copy_bytes(
            (void *)runtime.grant_base,
            read_data,
            sizeof(read_data)
        );
        build_vfs_result(
            message,
            MICROS_VFS_MESSAGE_READ,
            0,
            0,
            runtime.inflate_read_count
                ? runtime.grant_length + 1
                : sizeof(read_data),
            sizeof(read_data)
        );
        return true;
    }
    if (runtime.operation == FAKE_WRITE) {
        size_t transferred = runtime.grant_length;

        if (
            message->type != MICROS_VFS_MESSAGE_WRITE
            || runtime.grant_permissions != MICROS_GRANT_PERMISSION_READ
            || runtime.expected_write_offset
                > runtime.expected_write_size
            || runtime.grant_length
                > runtime.expected_write_size
                    - runtime.expected_write_offset
            || !bytes_equal(
                (const void *)runtime.grant_base,
                &runtime.expected_write[
                    runtime.expected_write_offset
                ],
                runtime.grant_length
            )
        ) {
            return false;
        }
        if (
            runtime.write_limit != 0
            && transferred > runtime.write_limit
        ) {
            transferred = runtime.write_limit;
        }
        runtime.expected_write_offset += transferred;
        build_vfs_result(
            message,
            MICROS_VFS_MESSAGE_WRITE,
            0,
            0,
            transferred,
            0
        );
        return true;
    }
    if (
        message->type != MICROS_VFS_MESSAGE_GETDENTS
        || runtime.grant_permissions != MICROS_GRANT_PERMISSION_WRITE
        || runtime.grant_length < MICROS_VFS_DIRECTORY_RECORD_SIZE
    ) {
        return false;
    }
    clear_bytes((void *)runtime.grant_base, runtime.grant_length);
    record = (struct micros_vfs_directory_record *)
        runtime.grant_base;
    record->size = MICROS_VFS_DIRECTORY_RECORD_SIZE;
    record->mode = UINT32_C(0x8000) | UINT32_C(0555);
    record->name_length = 2;
    record->name[0] = 's';
    record->name[1] = 'h';
    build_vfs_result(
        message,
        MICROS_VFS_MESSAGE_GETDENTS,
        0,
        0,
        MICROS_VFS_DIRECTORY_RECORD_SIZE,
        MICROS_VFS_DIRECTORY_RECORD_SIZE
    );
    return true;
}

micros_runtime_result_t micros_runtime_call(
    micros_endpoint_t destination,
    struct micros_ipc_message *message
)
{
    bool valid = false;

    ++runtime.call_count;
    if (runtime.inject_memory_faults > 0U) {
        --runtime.inject_memory_faults;
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    if (runtime.inject_vfs_grant_errors > 0U && destination == micros_application_vfs_endpoint) {
        uint32_t req_type = message->type;

        --runtime.inject_vfs_grant_errors;
        build_vfs_result(message, req_type, 0, 0, 0, 0);
        write_u32(&message->payload[8], (uint32_t)(int32_t)MICROS_VFS_RESULT_GRANT);
        return MICROS_SYSCALL_ABI_OK;
    }
    switch (runtime.operation) {
    case FAKE_SPAWN:
        valid = destination == micros_application_pm_endpoint
            && fake_spawn(message);
        break;
    case FAKE_EXEC_FAIL:
    case FAKE_EXEC_BOGUS_OK:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_EXEC
            && runtime.grantee == micros_application_pm_endpoint
            && runtime.grant_permissions == MICROS_GRANT_PERMISSION_READ
            && read_u32(message->payload + 8) == runtime.grant
            && read_u32(message->payload + 12) == runtime.grant_length;
        if (valid) {
            build_pm_result(
                message,
                MICROS_PM_MESSAGE_EXEC,
                runtime.operation == FAKE_EXEC_FAIL
                    ? MICROS_PM_RESULT_NOT_FOUND : MICROS_PM_RESULT_OK,
                0,
                MICROS_PM_EXIT_NONE,
                0
            );
        }
        break;
    case FAKE_FORK_PARENT:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_FORK
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && bytes_zero(message->payload + 4, 44);
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_FORK, MICROS_PM_RESULT_OK,
                12, MICROS_PM_EXIT_NONE, 0
            );
        }
        break;
    case FAKE_FORK_CHILD:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_FORK;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_FORK, MICROS_PM_RESULT_OK,
                0, MICROS_PM_EXIT_NONE, 0
            );
            write_u64(message->payload + 32, 12);
        }
        break;
    case FAKE_FORK_FAIL:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_FORK;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_FORK, MICROS_PM_RESULT_NO_SPACE,
                0, MICROS_PM_EXIT_NONE, 0
            );
        }
        break;
    case FAKE_FORK_BOGUS:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_FORK;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_FORK, MICROS_PM_RESULT_OK,
                0, MICROS_PM_EXIT_NONE, 0
            );
        }
        break;
    case FAKE_SOM26:
        valid = destination == micros_application_pm_endpoint
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION;
        if (valid && message->type == MICROS_PM_MESSAGE_WAIT) {
            valid = (read_u32(message->payload + 4) & MICROS_PM_WAIT_RUSAGE) != 0
                && read_u32(message->payload + 24) == runtime.grant
                && runtime.grant_active
                && runtime.grant_length == sizeof(struct micros_pm_rusage_snapshot);
            if (valid) {
                struct micros_pm_rusage_snapshot snap = {
                    .version = MICROS_PM_RUSAGE_SNAPSHOT_VERSION,
                    .size = MICROS_PM_RUSAGE_SNAPSHOT_SIZE,
                    .utime_ns = 9000,
                    .stime_ns = 2000,
                    .maxrss_kib = 48,
                };
                copy_bytes((void *)runtime.grant_base, &snap, sizeof(snap));
                build_pm_result(
                    message, MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_OK,
                    9, MICROS_PM_EXIT_SIGNALED, MICROS_SIGSEGV | MICROS_PM_EXIT_FLAG_COREDUMP
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_GETRUSAGE) {
            uint32_t g = read_u32(message->payload + 8);
            if (g != 0) {
                valid = g == runtime.grant && runtime.grant_active
                    && runtime.grant_length == sizeof(struct micros_pm_rusage_snapshot);
                if (valid) {
                    struct micros_pm_rusage_snapshot snap = {
                        .version = MICROS_PM_RUSAGE_SNAPSHOT_VERSION,
                        .size = MICROS_PM_RUSAGE_SNAPSHOT_SIZE,
                        .utime_ns = 12345,
                        .stime_ns = 6789,
                        .maxrss_kib = 64,
                    };
                    copy_bytes((void *)runtime.grant_base, &snap, sizeof(snap));
                }
            }
            if (valid) {
                clear_bytes(message, sizeof(*message));
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_GETRUSAGE);
                write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
                write_u64(message->payload + 16, 100);
                write_u64(message->payload + 24, 200);
                write_u64(message->payload + 32, 300);
                write_u64(message->payload + 40, 400);
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_RLIMIT) {
            clear_bytes(message, sizeof(*message));
            message->source = micros_application_pm_endpoint;
            message->type = MICROS_PM_MESSAGE_RESULT;
            write_u32(message->payload, MICROS_PM_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_PM_MESSAGE_RLIMIT);
            write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
            write_u64(message->payload + 16, 4096);
            write_u64(message->payload + 24, 65536);
        } else if (valid && message->type == MICROS_PM_MESSAGE_PTRACE) {
            uint32_t req = read_u32(message->payload + 4);
            uint64_t word = 0;

            if (req == MICROS_PM_PTRACE_GETREGS) {
                valid = read_u32(message->payload + 32) == runtime.grant
                    && runtime.grant_active
                    && runtime.grant_length == sizeof(struct micros_user_context);
                if (valid) {
                    struct micros_user_context ctx = {0};
                    ctx.sepc = UINT64_C(0x40001234);
                    ctx.a0 = UINT64_C(0xfeedface);
                    copy_bytes((void *)runtime.grant_base, &ctx, sizeof(ctx));
                }
            } else if (req == MICROS_PM_PTRACE_PEEKDATA) {
                word = UINT64_C(0x123456789abcdef0);
            }
            if (valid) {
                clear_bytes(message, sizeof(*message));
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_PTRACE);
                write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
                write_u64(message->payload + 16, word);
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_SHUTDOWN) {
            uint32_t act = read_u32(message->payload + 4);
            uint32_t flg = read_u32(message->payload + 8);
            uint32_t grace = read_u32(message->payload + 12);

            valid = act == MICROS_PM_SHUTDOWN_POWEROFF
                && flg == MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE
                && grace == 250;
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_SHUTDOWN, MICROS_PM_RESULT_ACCESS,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_SYNC
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_SYNC, MICROS_VFS_RESULT_OK, 0, 0, 0);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_FCHDIR
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 8) == 5
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_FCHDIR, 0, 0, 0, 0);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_PIPE
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 8) == (MICROS_VFS_FD_CLOEXEC | MICROS_VFS_FD_CLOFORK)
            && read_u32(message->payload + 12) == MICROS_VFS_OPEN_NONBLOCK
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_PIPE, 3, 4, 0, 0);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_DUP2
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == MICROS_VFS_DUP2_REJECT_SAME
            && read_u32(message->payload + 8) == 3
            && read_u32(message->payload + 12) == 6
            && read_u32(message->payload + 16) == MICROS_VFS_FD_CLOEXEC
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_DUP2, 6, 0, 0, 0);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_FUTIMENS
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 8) == 5
            && read_u32(message->payload + 12) == (MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET)
            && read_u64(message->payload + 16) == 100
            && read_u64(message->payload + 24) == 200
            && read_u64(message->payload + 32) == 0
            && read_u64(message->payload + 40) == 0
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_FUTIMENS, 0, 0, 0, 0);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_STAT
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == (MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_STAT_NOFOLLOW)
            && read_u32(message->payload + 24) == sizeof(struct micros_vfs_stat_info)
            && read_u32(message->payload + 40) == 5
            && runtime.grant_active
        ) {
            struct micros_vfs_stat_info info = {
                .ino = UINT64_C(0x100000002), .size = 12, .blocks = 1,
                .atime_ns = 100, .mtime_ns = 200, .ctime_ns = 300,
                .mode = UINT32_C(0x8000) | 0644U, .nlink = 2, .blksize = 4096,
            };
            copy_bytes((void *)runtime.grant_base, &info, sizeof(info));
            valid = true;
            clear_bytes(message, sizeof(*message));
            message->source = micros_application_vfs_endpoint;
            message->type = MICROS_VFS_MESSAGE_RESULT;
            write_u32(message->payload + 0, MICROS_VFS_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_VFS_MESSAGE_STAT);
            write_u32(message->payload + 8, MICROS_VFS_RESULT_OK);
            write_u32(message->payload + 20, info.mode);
            write_u64(message->payload + 24, info.size);
            write_u64(message->payload + 32, info.ino);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_FSTAT
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 8) == 5
            && read_u32(message->payload + 24) == sizeof(struct micros_vfs_stat_info)
            && runtime.grant_active
        ) {
            struct micros_vfs_stat_info info = {
                .ino = UINT64_C(0x100000003), .size = 24, .blocks = 1,
                .atime_ns = 400, .mtime_ns = 500, .ctime_ns = 600,
                .mode = UINT32_C(0x8000) | 0600U, .nlink = 1, .blksize = 4096,
            };
            copy_bytes((void *)runtime.grant_base, &info, sizeof(info));
            valid = true;
            clear_bytes(message, sizeof(*message));
            message->source = micros_application_vfs_endpoint;
            message->type = MICROS_VFS_MESSAGE_RESULT;
            write_u32(message->payload + 0, MICROS_VFS_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_VFS_MESSAGE_FSTAT);
            write_u32(message->payload + 8, MICROS_VFS_RESULT_OK);
            write_u32(message->payload + 20, info.mode);
            write_u64(message->payload + 24, info.size);
            write_u64(message->payload + 32, info.ino);
        } else if (
            destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_UTIMENS
            && read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == (MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_NOFOLLOW)
            && read_u32(message->payload + 40) == 5
            && runtime.grant_active
        ) {
            valid = true;
            build_vfs_result(message, MICROS_VFS_MESSAGE_UTIMENS, 0, 0, 0, 0);
        } else if (valid && message->type == MICROS_PM_MESSAGE_LOAD_INFO) {
            uint32_t grant = read_u32(message->payload + 8);
            uint32_t req_size = read_u32(message->payload + 12);
            struct micros_load_info li = {0};

            valid = grant == runtime.grant && req_size == MICROS_LOAD_INFO_SIZE
                && runtime.grant_active && runtime.grant_length == MICROS_LOAD_INFO_SIZE;
            if (valid) {
                li.version = MICROS_LOAD_INFO_VERSION;
                li.size = MICROS_LOAD_INFO_SIZE;
                li.fixed_scale = MICROS_LOAD_FIXED_SCALE;
                li.history_capacity = MICROS_LOAD_HISTORY_SLOTS;
                li.current_runnable = 4;
                li.sample_count = 19;
                li.live_processes = 7;
                li.avg_1m = 98304;
                li.avg_5m = 65536;
                li.avg_15m = 32768;
                copy_bytes((void *)runtime.grant_base, &li, sizeof(li));
                build_pm_result(
                    message, MICROS_PM_MESSAGE_LOAD_INFO, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_SERVICE) {
            uint32_t op = read_u32(message->payload + 4);
            uint32_t grant = read_u32(message->payload + 8);
            uint32_t req_size = read_u32(message->payload + 12);

            valid = grant == runtime.grant && runtime.grant_active
                && runtime.grant_length == req_size
                && (op == MICROS_PM_SERVICE_OP_UP || op == MICROS_PM_SERVICE_OP_QUERY
                    || op == MICROS_PM_SERVICE_OP_RESTART || op == MICROS_PM_SERVICE_OP_DOWN);
            if (valid) {
                clear_bytes(message, sizeof(*message));
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_SERVICE);
                write_u32(message->payload + 8, (uint32_t)(int32_t)MICROS_PM_RESULT_OK);
                write_u64(message->payload + 16, op == MICROS_PM_SERVICE_OP_DOWN ? 0 : 42);
                message->payload[24] = op == MICROS_PM_SERVICE_OP_DOWN ? 4 : 2;
                message->payload[25] = op == MICROS_PM_SERVICE_OP_RESTART ? 1 : 0;
                message->payload[26] = 2;
                message->payload[27] = 0;
                write_u32(message->payload + 28, op == MICROS_PM_SERVICE_OP_RESTART ? 2 : 1);
                write_u32(message->payload + 32, UINT32_C(0x00002010));
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_PROCESS_LIST) {
            uint32_t flags = read_u32(message->payload + 4);
            uint32_t grant = read_u32(message->payload + 8);
            uint32_t req_size = read_u32(message->payload + 12);
            struct micros_pm_system_snapshot_record rec = {0};

            valid = flags == MICROS_PM_PROCESS_LIST_FLAG_SYSTEM
                && grant == runtime.grant && req_size == MICROS_PM_PROCESS_LIST_BUFFER_SIZE
                && runtime.grant_active && runtime.grant_length == MICROS_PM_PROCESS_LIST_BUFFER_SIZE;
            if (valid) {
                clear_bytes((void *)runtime.grant_base, MICROS_PM_PROCESS_LIST_BUFFER_SIZE);
                rec.version = MICROS_PM_SYSTEM_RECORD_VERSION;
                rec.size = MICROS_PM_SYSTEM_RECORD_SIZE;
                rec.state = MICROS_PM_PROCESS_PUBLIC_RUNNING;
                rec.flags = MICROS_PM_PROCESS_FLAG_SERVICE | MICROS_PM_PROCESS_FLAG_READY;
                rec.endpoint = UINT32_C(0x1001);
                rec.priority = 2;
                rec.thread_count = 1;
                rec.command_length = 2;
                rec.command[0] = 'v';
                rec.command[1] = 'm';
                copy_bytes((void *)runtime.grant_base, &rec, sizeof(rec));
                clear_bytes(message, sizeof(*message));
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_PROCESS_LIST);
                write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
                write_u64(message->payload + 16, 1);
                write_u32(message->payload + 24, MICROS_PM_PROCESS_RECORD_SIZE);
                write_u32(message->payload + 28, MICROS_PM_PROCESS_RECORD_CAPACITY);
            }
        } else {
            valid = false;
        }
        break;
    case FAKE_WAIT:
        valid = destination == micros_application_pm_endpoint
            && fake_wait(message);
        break;
    case FAKE_WAIT_FLAGS:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_WAIT
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == MICROS_PM_WAIT_UNTRACED
            && read_u64(message->payload + 8) == 9;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_OK,
                9, MICROS_PM_EXIT_STOPPED, MICROS_SIGSTOP
            );
        }
        break;
    case FAKE_KILL:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_KILL
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == MICROS_SIGUSR1
            && read_u64(message->payload + 8) == 9;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_KILL, MICROS_PM_RESULT_OK,
                0, MICROS_PM_EXIT_NONE, 0
            );
        }
        break;
    case FAKE_SIGACTION:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_SIGACTION
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == MICROS_SIGUSR1
            && read_u32(message->payload + 12) == MICROS_SIG_CATCH
            && read_u64(message->payload + 24)
                == (uint64_t)(uintptr_t)micros_application_sigreturn_trampoline;
        if (valid) {
            clear_bytes(message, sizeof(*message));
            message->source = micros_application_pm_endpoint;
            message->type = MICROS_PM_MESSAGE_RESULT;
            write_u32(message->payload, MICROS_PM_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_PM_MESSAGE_SIGACTION);
            write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
            write_u32(message->payload + 12, (MICROS_SIG_CATCH << 16) | MICROS_SA_NODEFER);
            write_u64(message->payload + 16, UINT64_C(0x40001000));
            write_u64(message->payload + 24, UINT64_C(0x40001040));
            write_u64(message->payload + 32, MICROS_SIGNAL_BIT(MICROS_SIGUSR2));
        }
        break;
    case FAKE_SIGPROCMASK:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_SIGPROCMASK
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && read_u32(message->payload + 4) == MICROS_SIG_BLOCK
            && read_u64(message->payload + 8) == MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
        if (valid) {
            clear_bytes(message, sizeof(*message));
            message->source = micros_application_pm_endpoint;
            message->type = MICROS_PM_MESSAGE_RESULT;
            write_u32(message->payload, MICROS_PM_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_PM_MESSAGE_SIGPROCMASK);
            write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
            write_u64(message->payload + 16, MICROS_SIGNAL_BIT(MICROS_SIGUSR2));
            write_u64(message->payload + 24, MICROS_SIGNAL_BIT(MICROS_SIGTERM));
        }
        break;
    case FAKE_SIGSUSPEND:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_SIGSUSPEND
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION
            && read_u64(message->payload + 8) == 0;
        if (valid) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_SIGSUSPEND, MICROS_PM_RESULT_INTERRUPTED,
                0, MICROS_PM_EXIT_NONE, 0
            );
        }
        break;
    case FAKE_SIGTIMEDWAIT_OK:
    case FAKE_SIGTIMEDWAIT_BAD_SOURCE:
    case FAKE_SIGTIMEDWAIT_BAD_TOKEN:
        valid = destination == micros_application_pm_endpoint
            && message->type == MICROS_PM_MESSAGE_SIGTIMEDWAIT
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION;
        if (valid) {
            clear_bytes(message, sizeof(*message));
            message->source = runtime.operation == FAKE_SIGTIMEDWAIT_BAD_SOURCE
                ? micros_application_vfs_endpoint
                : micros_application_pm_endpoint;
            message->type = MICROS_PM_MESSAGE_RESULT;
            message->reply_token = runtime.operation == FAKE_SIGTIMEDWAIT_BAD_TOKEN ? 7U : 0U;
            write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
            write_u32(message->payload + 4, MICROS_PM_MESSAGE_SIGTIMEDWAIT);
            write_u32(message->payload + 8, MICROS_PM_RESULT_OK);
            write_u32(message->payload + 12, MICROS_SIGRTMIN);
            write_u32(message->payload + 16, (uint32_t)MICROS_SI_QUEUE);
            write_u32(message->payload + 20, 5U);
            write_u32(message->payload + 24, 1000U);
            write_u64(message->payload + 32, UINT64_C(0x1234));
        }
        break;
    case FAKE_JOB_CONTROL:
        valid = destination == micros_application_pm_endpoint
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION;
        if (valid && message->type == MICROS_PM_MESSAGE_SETPGID) {
            valid = read_u64(message->payload + 8) == 5 && read_u64(message->payload + 16) == 5;
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_SETPGID, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_GETPGID) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_GETPGID, MICROS_PM_RESULT_OK,
                5, MICROS_PM_EXIT_NONE, 0
            );
        } else if (valid && message->type == MICROS_PM_MESSAGE_SETSID) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_SETSID, MICROS_PM_RESULT_OK,
                7, MICROS_PM_EXIT_NONE, 0
            );
        } else if (valid && message->type == MICROS_PM_MESSAGE_GETSID) {
            build_pm_result(
                message, MICROS_PM_MESSAGE_GETSID, MICROS_PM_RESULT_OK,
                7, MICROS_PM_EXIT_NONE, 0
            );
        } else if (valid && message->type == MICROS_PM_MESSAGE_TCGETPGRP) {
            valid = read_u32(message->payload + 4) == 0;
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_TCGETPGRP, MICROS_PM_RESULT_OK,
                    5, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_TCSETPGRP) {
            valid = read_u32(message->payload + 4) == 0 && read_u64(message->payload + 8) == 5;
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_TCSETPGRP, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_KILL) {
            uint32_t scope = read_u32(message->payload + 16);

            valid = (scope == MICROS_PM_KILL_TARGET_PGID && read_u64(message->payload + 8) == 5)
                || (scope == MICROS_PM_KILL_TARGET_ALL && read_u64(message->payload + 8) == 0);
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_KILL, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            }
        } else if (valid && message->type == MICROS_PM_MESSAGE_WAIT) {
            valid = (read_u32(message->payload + 4) & MICROS_PM_WAIT_PGID) != 0
                && read_u64(message->payload + 8) == 5;
            if (valid) {
                build_pm_result(
                    message, MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_OK,
                    8, MICROS_PM_EXIT_SIGNALED, MICROS_SIGKILL
                );
            }
        } else {
            valid = false;
        }
        break;
    case FAKE_CREDENTIALS:
        if (destination == micros_application_pm_endpoint) {
            valid = read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION;
            if (valid && message->type == MICROS_PM_MESSAGE_GETCRED) {
                *message = (struct micros_ipc_message){0};
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_GETCRED);
                write_u32(message->payload + 12, 1);
                write_u32(message->payload + 16, 1000);
                write_u32(message->payload + 20, 0);
                write_u32(message->payload + 24, 0);
                write_u32(message->payload + 28, 2000);
                write_u32(message->payload + 32, 3000);
                write_u32(message->payload + 36, 3000);
            } else if (valid && message->type == MICROS_PM_MESSAGE_GROUPS
                       && read_u32(message->payload + 4) == MICROS_PM_GROUPS_GET) {
                *message = (struct micros_ipc_message){0};
                message->source = micros_application_pm_endpoint;
                message->type = MICROS_PM_MESSAGE_RESULT;
                write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
                write_u32(message->payload + 4, MICROS_PM_MESSAGE_GROUPS);
                write_u32(message->payload + 12, 2);
                write_u32(message->payload + 16, 300);
                write_u32(message->payload + 20, 400);
            } else if (valid && (message->type == MICROS_PM_MESSAGE_SETUID
                                 || message->type == MICROS_PM_MESSAGE_SETGID
                                 || message->type == MICROS_PM_MESSAGE_GROUPS)) {
                build_pm_result(
                    message, message->type, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0
                );
            } else {
                valid = false;
            }
        } else if (destination == micros_application_vfs_endpoint) {
            valid = read_u32(message->payload) == MICROS_VFS_PROTOCOL_VERSION;
            if (valid && message->type == MICROS_VFS_MESSAGE_UMASK) {
                build_vfs_result(message, MICROS_VFS_MESSAGE_UMASK, 0, 0022, 0, 0);
            } else if (valid && (message->type == MICROS_VFS_MESSAGE_CHMOD
                                 || message->type == MICROS_VFS_MESSAGE_FCHMOD
                                 || message->type == MICROS_VFS_MESSAGE_CHOWN
                                 || message->type == MICROS_VFS_MESSAGE_FCHOWN
                                 || message->type == MICROS_VFS_MESSAGE_ACCESS)) {
                build_vfs_result(message, message->type, 0, 0, 0, 0);
            } else {
                valid = false;
            }
        } else {
            valid = false;
        }
        break;
    case FAKE_TIMERS:
        if (destination == micros_application_pm_endpoint
            && read_u32(message->payload) == MICROS_PM_PROTOCOL_VERSION) {
            uint32_t mtype = message->type;
            uint32_t op = read_u32(message->payload + 4);
            uint32_t req_arg0 = read_u32(message->payload + 8);
            uint32_t req_arg1 = read_u32(message->payload + 12);

            valid = true;
            *message = (struct micros_ipc_message){0};
            message->source = micros_application_pm_endpoint;
            message->type = MICROS_PM_MESSAGE_RESULT;
            write_u32(message->payload + 0, MICROS_PM_PROTOCOL_VERSION);
            write_u32(message->payload + 4, mtype);
            if (mtype == MICROS_PM_MESSAGE_CLOCK) {
                if (op == MICROS_PM_CLOCK_GETRES) {
                    write_u64(message->payload + 24, MICROS_CLOCK_RESOLUTION_NS);
                } else if (op == MICROS_PM_CLOCK_GETTIME) {
                    write_u64(message->payload + 16, 42);
                    write_u64(message->payload + 24, 500);
                } else if (op == MICROS_PM_CLOCK_GETCPUCLOCKID) {
                    write_u32(message->payload + 12, MICROS_CLOCK_PID_TAG | 5U);
                }
            } else if (mtype == MICROS_PM_MESSAGE_NANOSLEEP) {
                write_u32(message->payload + 8, (uint32_t)(int32_t)MICROS_PM_RESULT_INTERRUPTED);
                write_u64(message->payload + 16, 1);
                write_u64(message->payload + 24, 250);
            } else if (mtype == MICROS_PM_MESSAGE_ITIMER) {
                write_u64(message->payload + 16, UINT64_C(1500000000));
                write_u64(message->payload + 24, UINT64_C(500000000));
            } else if (mtype == MICROS_PM_MESSAGE_TIMER) {
                if (op == MICROS_PM_TIMER_CREATE) {
                    write_u32(message->payload + 12, 7);
                } else if (op == MICROS_PM_TIMER_GETOVERRUN) {
                    write_u32(message->payload + 12, 3);
                } else if (op == MICROS_PM_TIMER_SETTIME || op == MICROS_PM_TIMER_GETTIME) {
                    write_u64(message->payload + 16, UINT64_C(20000000));
                    write_u64(message->payload + 24, UINT64_C(10000000));
                }
            } else if (mtype == MICROS_PM_MESSAGE_CONTAINER) {
                valid = (op == MICROS_PM_CONTAINER_UNSHARE && req_arg0 == MICROS_CLONE_NEWNET)
                    || (op == MICROS_PM_CONTAINER_SETNS && req_arg0 == MICROS_CLONE_NEWNET && req_arg1 == 1U)
                    || (op == MICROS_PM_CONTAINER_GET_INFO && req_arg0 == 0U);
                if (valid) {
                    write_u32(message->payload + 8, (uint32_t)MICROS_PM_RESULT_OK);
                    if (op == MICROS_PM_CONTAINER_GET_INFO) {
                        uint64_t packed = UINT64_C(1)
                            | (UINT64_C(2) << 8)
                            | (UINT64_C(3) << 16)
                            | (UINT64_C(4) << 24)
                            | (UINT64_C(5) << 32)
                            | (UINT64_C(6) << 40)
                            | (UINT64_C(2) << 48);
                        write_u64(message->payload + 16, 10U);
                        write_u64(message->payload + 24, 1U);
                        write_u64(message->payload + 32, packed);
                    }
                }
            } else {
                valid = false;
            }
        } else {
            valid = false;
        }
        break;
    case FAKE_PROCESS_LIST:
        valid = destination == micros_application_pm_endpoint
            && fake_process_list(message);
        break;
    case FAKE_OPEN:
        valid = destination == micros_application_vfs_endpoint
            && fake_open(message);
        break;
    case FAKE_CLOSE:
        valid = destination == micros_application_vfs_endpoint
            && message->type == MICROS_VFS_MESSAGE_CLOSE
            && read_u32(message->payload + 8) == 3;
        if (valid) {
            build_vfs_result(
                message,
                MICROS_VFS_MESSAGE_CLOSE,
                0,
                0,
                0,
                0
            );
        }
        break;
    case FAKE_READ:
    case FAKE_WRITE:
    case FAKE_GETDENTS:
        valid = destination == micros_application_vfs_endpoint
            && fake_transfer(message);
        break;
    case FAKE_VM_USER: {
        struct micros_vm_user_request req;
        valid = destination == micros_application_vm_endpoint
            && micros_vm_user_decode_request(message, &req) == MICROS_VM_USER_RESULT_OK;
        if (valid) {
            uint64_t addr = req.type == MICROS_VM_MESSAGE_MMAP ? MICROS_VM_DYNAMIC_BASE : 0;
            micros_vm_user_encode_reply(req.type, MICROS_VM_USER_RESULT_OK, addr, message);
            message->source = micros_application_vm_endpoint;
        }
        break;
    }
    case FAKE_CORRUPT_REPLY:
        valid = destination == micros_application_pm_endpoint;
        if (valid) {
            build_pm_result(
                message,
                MICROS_PM_MESSAGE_WAIT,
                MICROS_PM_RESULT_OK,
                9,
                MICROS_PM_EXIT_NORMAL,
                0
            );
            message->payload[47] = 1;
        }
        break;
    case FAKE_NONE:
        break;
    }
    return valid
        ? MICROS_SYSCALL_ABI_OK
        : MICROS_SYSCALL_ABI_ARGUMENT;
}

static void dummy_signal_handler(uint32_t signo, struct micros_signal_frame *frame)
{
    (void)signo;
    (void)frame;
}

static bool test_pm_clients(void)
{
    static const char *const arguments[] = {"echo", "hello"};
    static const char *const environment[] = {"PATH=/bin"};
    static const struct micros_spawn_descriptor_action actions[] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    struct micros_application_client client;
    struct micros_application_pm_result result = {0};
    struct micros_application_process_snapshot snapshot;
    enum micros_pm_result list_result = MICROS_PM_RESULT_BAD_TYPE;

    clear_bytes(&client, sizeof(client));
    fake_reset(FAKE_SPAWN);
    EXPECT_TRUE(
        micros_application_spawn(
            &client,
            "/bin/echo",
            arguments,
            2,
            environment,
            1,
            actions,
            3,
            &result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_OK
        && result.pid == 9
        && !runtime.grant_active
        && bytes_zero(client.page, sizeof(client.page))
    );

    fake_reset(FAKE_WAIT);
    EXPECT_TRUE(
        micros_application_wait(9, &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_OK
        && result.pid == 9
        && result.exit_kind == MICROS_PM_EXIT_NORMAL
        && result.exit_code == 3
    );

    clear_bytes(&snapshot, sizeof(snapshot));
    fake_reset(FAKE_PROCESS_LIST);
    EXPECT_TRUE(
        micros_application_process_list(
            &client,
            &snapshot,
            &list_result
        ) == MICROS_APPLICATION_CLIENT_OK
        && list_result == MICROS_PM_RESULT_OK
        && snapshot.record_count == 1
        && snapshot.records[0].pid == 1
        && snapshot.records[0].command_length == 4
        && bytes_zero(client.page, sizeof(client.page))
        && !runtime.grant_active
    );

    fake_reset(FAKE_EXEC_FAIL);
    EXPECT_TRUE(
        micros_application_exec(
            &client,
            "/bin/missing",
            arguments,
            2,
            environment,
            1,
            &result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_NOT_FOUND
        && result.pid == 0
        && !runtime.grant_active
        && bytes_zero(client.page, sizeof(client.page))
    );
    fake_reset(FAKE_EXEC_BOGUS_OK);
    EXPECT_TRUE(
        micros_application_exec(
            &client,
            "/bin/echo",
            arguments,
            2,
            environment,
            1,
            &result
        ) == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
        && !runtime.grant_active
        && bytes_zero(client.page, sizeof(client.page))
    );

    micros_application_pid = 5;
    fake_reset(FAKE_FORK_PARENT);
    EXPECT_TRUE(
        micros_application_fork(&result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_OK
        && result.pid == 12
        && micros_application_pid == 5
    );
    fake_reset(FAKE_FORK_CHILD);
    EXPECT_TRUE(
        micros_application_fork(&result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_OK
        && result.pid == 0
        && micros_application_pid == 12
    );
    fake_reset(FAKE_FORK_FAIL);
    EXPECT_TRUE(
        micros_application_fork(&result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_NO_SPACE
        && result.pid == 0
        && micros_application_pid == 12
    );
    fake_reset(FAKE_FORK_BOGUS);
    EXPECT_TRUE(
        micros_application_fork(&result) == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
    );

    {
        struct micros_application_sigaction_result sa_res;
        struct micros_application_sigprocmask_result sm_res;

        fake_reset(FAKE_WAIT_FLAGS);
        EXPECT_TRUE(
            micros_application_wait_flags(9, MICROS_PM_WAIT_UNTRACED, &result)
                == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && result.pid == 9
            && result.exit_kind == MICROS_PM_EXIT_STOPPED
            && result.exit_code == MICROS_SIGSTOP
            && micros_application_wait_flags(9, UINT32_C(0x10), &result)
                == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        );
        fake_reset(FAKE_KILL);
        EXPECT_TRUE(
            micros_application_kill(9, MICROS_SIGUSR1, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && micros_application_kill(9, 99, &result) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        );
        fake_reset(FAKE_SIGACTION);
        EXPECT_TRUE(
            micros_application_sigaction(
                MICROS_SIGUSR1, MICROS_SIG_CATCH, dummy_signal_handler, 0, 0, &sa_res
            ) == MICROS_APPLICATION_CLIENT_OK
            && sa_res.result == MICROS_PM_RESULT_OK
            && sa_res.disposition == MICROS_SIG_CATCH
            && sa_res.flags == MICROS_SA_NODEFER
            && sa_res.mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR2)
            && micros_application_sigaction(
                MICROS_SIGUSR1, MICROS_SIG_CATCH, NULL, 0, 0, &sa_res
            ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            && micros_application_sigaction(
                MICROS_SIGUSR1, MICROS_SIG_DFL, dummy_signal_handler, 0, 0, &sa_res
            ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            && micros_application_sigaction(
                MICROS_SIGUSR1, 0, NULL, MICROS_SIGNAL_BIT(MICROS_SIGUSR2),
                MICROS_PM_SIGACTION_QUERY_ONLY, &sa_res
            ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        );
        fake_reset(FAKE_SIGPROCMASK);
        EXPECT_TRUE(
            micros_application_sigprocmask(
                MICROS_SIG_BLOCK, MICROS_SIGNAL_BIT(MICROS_SIGUSR1), &sm_res
            ) == MICROS_APPLICATION_CLIENT_OK
            && sm_res.result == MICROS_PM_RESULT_OK
            && sm_res.old_mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR2)
            && sm_res.pending_mask == MICROS_SIGNAL_BIT(MICROS_SIGTERM)
            && micros_application_sigprocmask(MICROS_SIG_QUERY, 1, &sm_res)
                == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        );
        fake_reset(FAKE_SIGSUSPEND);
        EXPECT_TRUE(
            micros_application_sigsuspend(0, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_INTERRUPTED
            && micros_application_sigsuspend(~MICROS_SIGNAL_ALL_MASK, &result)
                == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        );
        {
            struct micros_application_sigwait_result sw_res;

            fake_reset(FAKE_SIGTIMEDWAIT_OK);
            EXPECT_TRUE(
                micros_application_sigtimedwait(
                    MICROS_SIGNAL_BIT(MICROS_SIGRTMIN), false, 0, 0, &sw_res
                ) == MICROS_APPLICATION_CLIENT_OK
                && sw_res.result == MICROS_PM_RESULT_OK
                && sw_res.signo == MICROS_SIGRTMIN
                && sw_res.si_code == MICROS_SI_QUEUE
                && sw_res.si_pid == 5U
                && sw_res.si_uid == 1000U
                && sw_res.si_value == UINT64_C(0x1234)
            );
            fake_reset(FAKE_SIGTIMEDWAIT_BAD_SOURCE);
            EXPECT_TRUE(
                micros_application_sigtimedwait(
                    MICROS_SIGNAL_BIT(MICROS_SIGRTMIN), false, 0, 0, &sw_res
                ) == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
            );
            fake_reset(FAKE_SIGTIMEDWAIT_BAD_TOKEN);
            EXPECT_TRUE(
                micros_application_sigtimedwait(
                    MICROS_SIGNAL_BIT(MICROS_SIGRTMIN), false, 0, 0, &sw_res
                ) == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
            );
        }
        fake_reset(FAKE_JOB_CONTROL);
        EXPECT_TRUE(
            micros_application_setpgid(5, 5, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && micros_application_getpgid(5, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK && result.pid == 5
            && micros_application_setsid(&result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK && result.pid == 7
            && micros_application_getsid(0, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK && result.pid == 7
            && micros_application_tcgetpgrp(0, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK && result.pid == 5
            && micros_application_tcsetpgrp(0, 5, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && micros_application_kill_group(5, MICROS_SIGTERM, &result)
                == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && micros_application_kill_all(MICROS_SIGTERM, &result)
                == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && micros_application_wait_pgid(5, 0, &result) == MICROS_APPLICATION_CLIENT_OK
            && result.result == MICROS_PM_RESULT_OK
            && result.pid == 8 && result.exit_kind == MICROS_PM_EXIT_SIGNALED
            && result.exit_code == MICROS_SIGKILL
        );
        {
            struct micros_application_cred_result cred;
            struct micros_application_groups_result grps;
            struct micros_application_vfs_result vr;
            static const uint32_t set_g[2] = {300, 400};

            fake_reset(FAKE_CREDENTIALS);
            EXPECT_TRUE(
                micros_application_getcred(&cred) == MICROS_APPLICATION_CLIENT_OK
                && cred.result == MICROS_PM_RESULT_OK
                && cred.ruid == 1000 && cred.euid == 0 && cred.egid == 3000 && cred.ngroups == 1
                && micros_application_setuid(1000, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_seteuid(1000, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setreuid(1000, 0, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setresuid(1000, 0, 0, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setgid(2000, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setegid(2000, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setregid(2000, 3000, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setresgid(2000, 3000, 3000, &result)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_setgroups(2, set_g, &result) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_getgroups(&grps) == MICROS_APPLICATION_CLIENT_OK
                && grps.ngroups == 2 && grps.groups[0] == 300 && grps.groups[1] == 400
                && micros_application_umask(0077, &vr) == MICROS_APPLICATION_CLIENT_OK
                && vr.result == MICROS_VFS_RESULT_OK && vr.mode == 0022
                && micros_application_chmod(&client, "/f", 0755, &vr)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_fchmod(3, 0644, &vr) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_chown(&client, "/f", 1000, 2000, &vr)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_fchown(3, 1000, 2000, &vr) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_access(&client, "/f", MICROS_VFS_R_OK, &vr)
                    == MICROS_APPLICATION_CLIENT_OK
            );
        }
        {
            struct micros_application_time_result tr;

            fake_reset(FAKE_TIMERS);
            EXPECT_TRUE(
                micros_application_clock_getres(MICROS_CLOCK_MONOTONIC, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.result == MICROS_PM_RESULT_OK && tr.nsec == MICROS_CLOCK_RESOLUTION_NS
                && micros_application_clock_gettime(MICROS_CLOCK_REALTIME, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.sec == 42 && tr.nsec == 500
                && micros_application_clock_getcpuclockid(5U, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.result == MICROS_PM_RESULT_OK
                && tr.value_u32 == (MICROS_CLOCK_PID_TAG | 5U)
                && micros_application_clock_gettime(MICROS_CLOCK_PID_TAG | 5U, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.sec == 42 && tr.nsec == 500
                && micros_application_clock_getres(MICROS_CLOCK_PID_TAG | 5U, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.nsec == MICROS_CLOCK_RESOLUTION_NS
                && micros_application_clock_getcpuclockid(MICROS_CLOCK_PID_TAG, &tr)
                    == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
                && micros_application_clock_settime(MICROS_CLOCK_REALTIME, 100, 0, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_nanosleep(2, 0, &tr) == MICROS_APPLICATION_CLIENT_OK
                && tr.result == MICROS_PM_RESULT_INTERRUPTED && tr.sec == 1 && tr.nsec == 250
                && micros_application_clock_nanosleep(
                    MICROS_CLOCK_MONOTONIC, MICROS_TIMER_ABSTIME, 5, 0, &tr
                ) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_alarm(5, &tr) == MICROS_APPLICATION_CLIENT_OK
                && tr.value_u32 == 2
                && micros_application_setitimer(MICROS_ITIMER_REAL, 1000, 500, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.sec == UINT64_C(1500000000) && tr.nsec == UINT64_C(500000000)
                && micros_application_getitimer(MICROS_ITIMER_REAL, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_timer_create(MICROS_CLOCK_MONOTONIC, MICROS_SIGUSR1, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.value_u32 == 7
                && micros_application_timer_settime(7, 0, 20000000, 10000000, &tr)
                    == MICROS_APPLICATION_CLIENT_OK
                && tr.sec == UINT64_C(20000000)
                && micros_application_timer_gettime(7, &tr) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_timer_getoverrun(7, &tr) == MICROS_APPLICATION_CLIENT_OK
                && tr.value_u32 == 3
                && micros_application_timer_delete(7, &tr) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_container_unshare(MICROS_CLONE_NEWNET, &result)
                    == MICROS_APPLICATION_CLIENT_OK
                && result.result == MICROS_PM_RESULT_OK
                && micros_application_container_setns(MICROS_CLONE_NEWNET, 1U, &result)
                    == MICROS_APPLICATION_CLIENT_OK
                && result.result == MICROS_PM_RESULT_OK
                && micros_application_container_setns(
                    MICROS_CLONE_NEWNET, MICROS_NET_NS_CAPACITY, &result
                ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            );
            struct micros_application_container_info cinfo = {0};
            EXPECT_TRUE(
                micros_application_container_get_info(&cinfo, NULL, 0U, &result)
                    == MICROS_APPLICATION_CLIENT_OK
                && result.result == MICROS_PM_RESULT_OK
                && cinfo.ns_pid == 10U && cinfo.ns_ppid == 1U
                && cinfo.uts_ns == 1U && cinfo.pid_ns == 2U
                && cinfo.mnt_ns == 3U && cinfo.cgroup_id == 4U
                && cinfo.pending_pid_ns == 5U && cinfo.hostname_len == 6U
                && cinfo.net_ns == 2U
            );
        }
    }
    return true;
}

static bool test_vfs_clients(void)
{
    static const uint8_t write_data[] = {'x', 'y'};
    static const uint8_t read_data[] = {'a', 'b', 'c'};
    struct micros_application_client client;
    struct micros_application_vfs_result result;

    clear_bytes(&client, sizeof(client));
    fake_reset(FAKE_OPEN);
    EXPECT_TRUE(
        micros_application_open(
            &client,
            "/etc/motd",
            MICROS_VFS_OPEN_READ,
            0,
            &result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK
        && result.descriptor == 3
    );
    fake_reset(FAKE_READ);
    EXPECT_TRUE(
        micros_application_read(&client, 3, sizeof(client.page), &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result.count == sizeof(read_data)
        && bytes_equal(client.page, read_data, sizeof(read_data))
        && !runtime.grant_active
    );
    fake_reset(FAKE_WRITE);
    runtime.expected_write[0] = 'x';
    runtime.expected_write[1] = 'y';
    runtime.expected_write_size = sizeof(write_data);
    EXPECT_TRUE(
        micros_application_write(
            &client,
            1,
            write_data,
            sizeof(write_data),
            &result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.count == sizeof(write_data)
        && !runtime.grant_active
    );
    fake_reset(FAKE_WRITE);
    copy_bytes(runtime.expected_write, "hello", 5);
    runtime.expected_write_size = 5;
    runtime.write_limit = 2;
    EXPECT_TRUE(
        micros_application_write_all(
            &client,
            1,
            (const uint8_t *)"hello",
            5,
            &result.result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK
        && runtime.call_count == 3
        && runtime.expected_write_offset == 5
        && !runtime.grant_active
    );
    /* B13-F007 regression: aliased write_all from client.page with 1-byte partial writes */
    fake_reset(FAKE_WRITE);
    copy_bytes(client.page, "abcdef", 6);
    copy_bytes(runtime.expected_write, "abcdef", 6);
    runtime.expected_write_size = 6;
    runtime.write_limit = 1;
    EXPECT_TRUE(
        micros_application_write_all(
            &client,
            1,
            client.page,
            6,
            &result.result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK
        && runtime.call_count == 6
        && runtime.expected_write_offset == 6
        && bytes_equal(client.page, "abcdef", 6)
        && !runtime.grant_active
    );
    /* Regression: invalid descriptor on write_all(count=0), lower-bound overlap, and inflated VFS count */
    client.page[0] = 'Z';
    EXPECT_TRUE(
        micros_application_write_all(
            &client,
            MICROS_SPAWN_DESCRIPTOR_CAPACITY,
            client.page,
            0,
            &result.result
        ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        && client.page[0] == 'Z'
    );
    EXPECT_TRUE(
        micros_application_write(
            &client,
            MICROS_SPAWN_DESCRIPTOR_CAPACITY,
            (const uint8_t *)"x",
            1,
            &result
        ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        && client.page[0] == 'Z'
    );
    EXPECT_TRUE(
        micros_application_read(
            &client,
            MICROS_SPAWN_DESCRIPTOR_CAPACITY,
            1,
            &result
        ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        && client.page[0] == 'Z'
    );
    {
        struct {
            uint8_t prefix[4096];
            struct micros_application_client overlapped;
        } adjacent;
        uint8_t *straddle = &adjacent.prefix[4094];

        clear_bytes(&adjacent, sizeof(adjacent));
        adjacent.overlapped.page[0] = 'K';
        EXPECT_TRUE(
            micros_application_write(
                &adjacent.overlapped,
                1,
                straddle,
                4,
                &result
            ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            && adjacent.overlapped.page[0] == 'K'
        );
        EXPECT_TRUE(
            micros_application_write_all(
                &adjacent.overlapped,
                1,
                straddle,
                4,
                &result.result
            ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            && adjacent.overlapped.page[0] == 'K'
        );
    }
    fake_reset(FAKE_READ);
    runtime.inflate_read_count = true;
    EXPECT_TRUE(
        micros_application_read(&client, 3, 16, &result)
            == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
        && !runtime.grant_active
    );
    fake_reset(FAKE_GETDENTS);
    EXPECT_TRUE(
        micros_application_getdents(
            &client,
            3,
            sizeof(client.page),
            &result
        ) == MICROS_APPLICATION_CLIENT_OK
        && result.count == MICROS_VFS_DIRECTORY_RECORD_SIZE
        && ((struct micros_vfs_directory_record *)client.page)
                ->name_length == 2
    );
    fake_reset(FAKE_CLOSE);
    EXPECT_TRUE(
        micros_application_close(3, &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK
    );
    return true;
}

static bool test_open_publishes_after_staging_cleanup(void)
{
    union {
        struct micros_application_client client;
        struct micros_application_vfs_result result;
    } storage;

    fake_reset(FAKE_OPEN);
    EXPECT_TRUE(micros_application_open(&storage.client, "/etc/motd", MICROS_VFS_OPEN_READ, 0,
        &storage.result) == MICROS_APPLICATION_CLIENT_OK && storage.result.result == MICROS_VFS_RESULT_OK
        && storage.result.descriptor == 3 && storage.result.mode == (UINT32_C(0x8000) | 0444U)
        && !runtime.grant_active);
    return true;
}

static bool test_failure_publication(void)
{
    struct micros_application_client client;
    struct micros_application_pm_result result = {
        .result = MICROS_PM_RESULT_ACCESS,
        .exit_kind = MICROS_PM_EXIT_FAULT,
        .exit_code = 55,
        .pid = 88,
    };
    struct micros_application_pm_result sentinel = result;

    clear_bytes(&client, sizeof(client));
    fake_reset(FAKE_CORRUPT_REPLY);
    EXPECT_TRUE(
        micros_application_wait(9, &result)
            == MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL
        && bytes_equal(&result, &sentinel, sizeof(result))
    );

    fake_reset(FAKE_SPAWN);
    runtime.revoke_fails = true;
    EXPECT_TRUE(
        micros_application_spawn(
            &client,
            "/bin/echo",
            (const char *const[]){"echo"},
            1,
            (const char *const[]){"PATH=/bin"},
            1,
            NULL,
            0,
            &result
        ) == MICROS_APPLICATION_CLIENT_ERROR_INVARIANT
        && bytes_equal(&result, &sentinel, sizeof(result))
        && runtime.grant_active
        && bytes_zero(client.page, sizeof(client.page))
    );
    return true;
}

static bool test_vm_clients(void)
{
    struct micros_application_client client;
    struct micros_application_vm_result res = {0};

    clear_bytes(&client, sizeof(client));
    fake_reset(FAKE_VM_USER);
    EXPECT_TRUE(
        micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && res.address == MICROS_VM_DYNAMIC_BASE
    );
    EXPECT_TRUE(
        micros_application_mmap_backing(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_SHARED, UINT64_C(0x100000007), 3, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && res.address == MICROS_VM_DYNAMIC_BASE
    );
    EXPECT_TRUE(
        micros_application_vm_populate_page(
            &client, MICROS_VM_DYNAMIC_BASE, 0, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && !runtime.grant_active
    );
    EXPECT_TRUE(
        micros_application_vm_msync_check(
            MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
    );
    EXPECT_TRUE(
        micros_application_vm_mlock(
            MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && micros_application_vm_munlock(
            MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && micros_application_vm_mlockall(
            MICROS_VM_MCL_CURRENT | MICROS_VM_MCL_FUTURE, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && micros_application_vm_munlockall(&res) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
    );
    EXPECT_TRUE(
        micros_application_mprotect(
            MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
        && res.address == 0
    );
    EXPECT_TRUE(
        micros_application_munmap(
            MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, &res
        ) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VM_USER_RESULT_OK
    );
    EXPECT_TRUE(
        micros_application_mmap(0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, 0, NULL)
            == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
    );
    return true;
}

static bool test_pm_som26_clients(void)
{
    struct micros_application_pm_result pm = {0};
    struct micros_pm_rusage_snapshot ru = {0};
    struct micros_user_context regs = {0};
    uint64_t u = 0, s = 0, cu = 0, cs = 0, cur = 0, max = 0, word = 0;

    fake_reset(FAKE_SOM26);
    EXPECT_TRUE(
        micros_application_wait_rusage(9, 0, &ru, &pm) == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK && pm.pid == 9
        && pm.exit_code == (MICROS_SIGSEGV | MICROS_PM_EXIT_FLAG_COREDUMP)
        && ru.utime_ns == 9000 && ru.stime_ns == 2000 && ru.maxrss_kib == 48
        && !runtime.grant_active
    );
    EXPECT_TRUE(
        micros_application_getrusage(MICROS_PM_RUSAGE_SELF, &ru, &pm)
            == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK
        && ru.utime_ns == 12345 && ru.stime_ns == 6789 && ru.maxrss_kib == 64
        && !runtime.grant_active
    );
    EXPECT_TRUE(
        micros_application_times(&u, &s, &cu, &cs, &pm) == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK
        && u == 100 && s == 200 && cu == 300 && cs == 400
    );
    EXPECT_TRUE(
        micros_application_getrlimit(MICROS_PM_RLIMIT_CORE, &cur, &max, &pm)
            == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK && cur == 4096 && max == 65536
        && micros_application_setrlimit(MICROS_PM_RLIMIT_CORE, 4096, 65536, &pm)
            == MICROS_APPLICATION_CLIENT_OK
    );
    EXPECT_TRUE(
        micros_application_ptrace(
            MICROS_PM_PTRACE_GETREGS, 9, 0, 0, &regs, NULL, &pm
        ) == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK
        && regs.sepc == UINT64_C(0x40001234) && regs.a0 == UINT64_C(0xfeedface)
        && !runtime.grant_active
    );
    EXPECT_TRUE(
        micros_application_ptrace(
            MICROS_PM_PTRACE_PEEKDATA, 9, UINT64_C(0x40001000), 0, NULL, &word, &pm
        ) == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK && word == UINT64_C(0x123456789abcdef0)
    );
    {
        struct micros_application_vfs_result vfs = {0};
        struct micros_load_info li = {0};
        struct micros_application_client cli;
        struct micros_application_system_process_snapshot ssnap = {0};
        enum micros_pm_result pr = MICROS_PM_RESULT_STATE;

        clear_bytes(&cli, sizeof(cli));
        EXPECT_TRUE(
            micros_application_shutdown(
                MICROS_PM_SHUTDOWN_POWEROFF, MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE, 250, &pm
            ) == MICROS_APPLICATION_CLIENT_OK
            && pm.result == MICROS_PM_RESULT_ACCESS
            && micros_application_shutdown(0, 0, 0, &pm)
                == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            && micros_application_sync(&vfs) == MICROS_APPLICATION_CLIENT_OK
            && vfs.result == MICROS_VFS_RESULT_OK
            && micros_application_load_info(&li, &pm) == MICROS_APPLICATION_CLIENT_OK
            && pm.result == MICROS_PM_RESULT_OK
            && li.current_runnable == 4 && li.sample_count == 19 && li.avg_1m == 98304
            && micros_application_system_process_list(&cli, &ssnap, &pr)
                == MICROS_APPLICATION_CLIENT_OK
            && pr == MICROS_PM_RESULT_OK && ssnap.record_count == 1
            && (ssnap.records[0].flags & MICROS_PM_PROCESS_FLAG_SERVICE) != 0
            && ssnap.records[0].command_length == 2
            && ssnap.records[0].command[0] == 'v' && ssnap.records[0].command[1] == 'm'
        );
        {
            const char *sv_argv[2] = {"/bin/httpd", "-q"};
            struct micros_application_service_status sst = {0};

            EXPECT_TRUE(
                micros_application_service_up(
                    "web", "/bin/httpd", sv_argv, 2, 2, 0, &sst, &pm
                ) == MICROS_APPLICATION_CLIENT_OK
                && pm.result == MICROS_PM_RESULT_OK
                && sst.pid == 42 && sst.rs_state == 2 && sst.max_restarts == 2
                && sst.instance_id == 1 && sst.endpoint == UINT32_C(0x00002010)
                && micros_application_service_control(
                    MICROS_PM_SERVICE_OP_RESTART, "web", &sst, &pm
                ) == MICROS_APPLICATION_CLIENT_OK
                && pm.result == MICROS_PM_RESULT_OK
                && sst.restart_count == 1 && sst.instance_id == 2
                && micros_application_service_control(
                    MICROS_PM_SERVICE_OP_DOWN, "web", &sst, &pm
                ) == MICROS_APPLICATION_CLIENT_OK
                && pm.result == MICROS_PM_RESULT_OK && sst.pid == 0 && sst.rs_state == 4
                && micros_application_service_up(
                    "web", "relative", sv_argv, 2, 2, 0, &sst, &pm
                ) == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            );
        }
        {
            struct micros_vfs_stat_info si = {0};
            struct micros_vfs_utimens ut = {
                .atime_ns = 100, .mtime_ns = 200,
                .flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET,
            };
            struct micros_vfs_utimens bad_ut = {
                .atime_ns = 100, .mtime_ns = 200,
                .flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET,
                .reserved = 1,
            };

            EXPECT_TRUE(
                micros_application_fchdir(5, &vfs) == MICROS_APPLICATION_CLIENT_OK
                && vfs.result == MICROS_VFS_RESULT_OK
                && micros_application_pipe_flags(
                    MICROS_VFS_FD_CLOEXEC | MICROS_VFS_FD_CLOFORK,
                    MICROS_VFS_OPEN_NONBLOCK, &vfs
                ) == MICROS_APPLICATION_CLIENT_OK
                && vfs.descriptor == 3 && vfs.mode == 4
                && micros_application_dup3(3, 6, MICROS_VFS_FD_CLOEXEC, &vfs)
                    == MICROS_APPLICATION_CLIENT_OK
                && vfs.descriptor == 6
                && micros_application_futimens(5, &bad_ut, &vfs)
                    == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
                && micros_application_utimensat(&cli, true, 5, "a", true, &bad_ut, &vfs)
                    == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
                && micros_application_futimens(5, &ut, &vfs) == MICROS_APPLICATION_CLIENT_OK
                && micros_application_utimensat(&cli, true, 5, "a", true, &ut, &vfs)
                    == MICROS_APPLICATION_CLIENT_OK
                && micros_application_statat_info(&cli, true, 5, "a", true, &si, &vfs)
                    == MICROS_APPLICATION_CLIENT_OK
                && si.atime_ns == 100 && si.mtime_ns == 200 && si.nlink == 2
                && micros_application_fstat_info(&cli, 5, &si, &vfs)
                    == MICROS_APPLICATION_CLIENT_OK
                && si.atime_ns == 400 && si.mtime_ns == 500 && si.size == 24
            );
        }
    }
    return true;
}

static bool test_reclaim_fault_retries(void)
{
    struct micros_application_client client = {0};
    struct micros_application_vfs_result vfs = {0};
    struct micros_application_vm_result vm = {0};
    struct micros_application_pm_result pm = {0};

    fake_reset(FAKE_READ);
    runtime.inject_memory_faults = 2U;
    EXPECT_TRUE(
        micros_application_read(&client, 3, 4, &vfs) == MICROS_APPLICATION_CLIENT_OK
        && vfs.result == MICROS_VFS_RESULT_OK
        && vfs.count == 3
        && runtime.call_count == 3U
        && !runtime.grant_active
    );

    fake_reset(FAKE_READ);
    runtime.inject_vfs_grant_errors = 1U;
    EXPECT_TRUE(
        micros_application_read(&client, 3, 4, &vfs) == MICROS_APPLICATION_CLIENT_OK
        && vfs.result == MICROS_VFS_RESULT_OK
        && vfs.count == 3
        && runtime.call_count == 2U
        && !runtime.grant_active
    );

    fake_reset(FAKE_VM_USER);
    runtime.inject_memory_faults = 1U;
    EXPECT_TRUE(
        micros_application_mmap(
            0, 4096, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
        ) == MICROS_APPLICATION_CLIENT_OK
        && vm.result == MICROS_VM_USER_RESULT_OK
        && runtime.call_count == 2U
    );

    fake_reset(FAKE_WAIT);
    runtime.inject_memory_faults = 1U;
    EXPECT_TRUE(
        micros_application_wait(9, &pm) == MICROS_APPLICATION_CLIENT_OK
        && pm.result == MICROS_PM_RESULT_OK
        && pm.pid == 9
        && runtime.call_count == 2U
    );

    return true;
}

int main(void)
{
    if (
        !test_pm_clients()
        || !test_pm_som26_clients()
        || !test_vfs_clients()
        || !test_open_publishes_after_staging_cleanup()
        || !test_vm_clients()
        || !test_failure_publication()
        || !test_reclaim_fault_retries()
    ) {
        return 1;
    }
    printf("application client tests passed\n");
    return 0;
}
