#include "lib/application/client_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/application_runtime.h"
#include "micros/grant.h"
#include "micros/rs.h"
#include "micros/runtime.h"
#include "micros/signal.h"

static bool application_client_pm_result_is_valid(
    const struct micros_ipc_message *message,
    uint32_t request_type,
    uint64_t selected_pid,
    struct micros_application_pm_result *result
)
{
    struct micros_application_pm_result candidate;
    int32_t service_result;

    service_result = (int32_t)application_client_read_u32(
        &message->payload[8]
    );
    if (
        message->source != micros_application_pm_endpoint
        || message->type != MICROS_PM_MESSAGE_RESULT
        || message->reply_token != 0
        || application_client_read_u32(&message->payload[0])
            != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message->payload[4])
            != request_type
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message->payload[12]) != 0
        || !application_client_bytes_zero(&message->payload[32], 16)
    ) {
        return false;
    }
    candidate.result = (enum micros_pm_result)service_result;
    candidate.pid = application_client_read_u64(
        &message->payload[16]
    );
    candidate.exit_kind = (enum micros_pm_exit_kind)
        application_client_read_u32(&message->payload[24]);
    candidate.exit_code = (int32_t)application_client_read_u32(
        &message->payload[28]
    );
    if (candidate.result != MICROS_PM_RESULT_OK) {
        if (
            candidate.pid != 0
            || candidate.exit_kind != MICROS_PM_EXIT_NONE
            || candidate.exit_code != 0
        ) {
            return false;
        }
    } else if (
        request_type == MICROS_PM_MESSAGE_GETPGID
        || request_type == MICROS_PM_MESSAGE_GETSID
    ) {
        if (
            candidate.exit_kind != MICROS_PM_EXIT_NONE
            || candidate.exit_code != 0
        ) {
            return false;
        }
    } else if (
        request_type == MICROS_PM_MESSAGE_SPAWN
        || request_type == MICROS_PM_MESSAGE_SETSID
        || request_type == MICROS_PM_MESSAGE_TCGETPGRP
    ) {
        if (
            candidate.pid == 0
            || candidate.exit_kind != MICROS_PM_EXIT_NONE
            || candidate.exit_code != 0
        ) {
            return false;
        }
    } else if (
        request_type == MICROS_PM_MESSAGE_KILL
        || request_type == MICROS_PM_MESSAGE_SIGQUEUE
        || request_type == MICROS_PM_MESSAGE_SETPGID
        || request_type == MICROS_PM_MESSAGE_TCSETPGRP
        || request_type == MICROS_PM_MESSAGE_TIOCSCTTY
        || request_type == MICROS_PM_MESSAGE_SETUID
        || request_type == MICROS_PM_MESSAGE_SETGID
        || request_type == MICROS_PM_MESSAGE_GROUPS
        || request_type == MICROS_PM_MESSAGE_SHUTDOWN
        || request_type == MICROS_PM_MESSAGE_LOAD_INFO
    ) {
        if (
            candidate.pid != 0
            || candidate.exit_kind != MICROS_PM_EXIT_NONE
            || candidate.exit_code != 0
        ) {
            return false;
        }
    } else if (request_type == MICROS_PM_MESSAGE_WAIT) {
        if (candidate.pid == 0) {
            if (candidate.exit_kind != MICROS_PM_EXIT_NONE || candidate.exit_code != 0) {
                return false;
            }
        } else if (
            (selected_pid != 0 && candidate.pid != selected_pid)
            || (candidate.exit_kind != MICROS_PM_EXIT_NORMAL
                && candidate.exit_kind != MICROS_PM_EXIT_FAULT
                && candidate.exit_kind != MICROS_PM_EXIT_SIGNALED
                && candidate.exit_kind != MICROS_PM_EXIT_STOPPED
                && candidate.exit_kind != MICROS_PM_EXIT_CONTINUED)
        ) {
            return false;
        }
    } else {
        return false;
    }
    *result = candidate;
    return true;
}

static enum micros_application_client_error
application_client_pm_image_call(
    struct micros_application_client *client,
    uint32_t message_type,
    uint32_t flags,
    uint32_t extra_u32,
    size_t request_size,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;

    application_client_clear(&message, sizeof(message));
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)client->page,
            request_size,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        application_client_clear(
            client->page,
            sizeof(client->page)
        );
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)client->page, request_size, MICROS_GRANT_PERMISSION_READ
    );
    message.type = message_type;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    application_client_write_u32(&message.payload[4], flags);
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(&message.payload[12], (uint32_t)request_size);
    application_client_write_u32(&message.payload[16], extra_u32);
    error = application_client_pm_call(&message);
    revoked = micros_runtime_grant_revoke(grant)
        == MICROS_SYSCALL_ABI_OK;
    application_client_clear(client->page, sizeof(client->page));
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!application_client_pm_result_is_valid(
        &message,
        message_type,
        0,
        &candidate
    )) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (
        message_type == MICROS_PM_MESSAGE_EXEC
        && candidate.result == MICROS_PM_RESULT_OK
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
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
    size_t request_size;
    enum micros_spawn_request_build_error build_error;

    if (client == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    build_error = micros_spawn_request_build(
        client->page,
        sizeof(client->page),
        path,
        arguments,
        argument_count,
        environment,
        environment_count,
        descriptor_actions,
        descriptor_action_count,
        &request_size
    );
    if (build_error != MICROS_SPAWN_REQUEST_BUILD_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_pm_image_call(
        client,
        MICROS_PM_MESSAGE_SPAWN,
        0,
        0,
        request_size,
        result
    );
}

enum micros_application_client_error micros_application_exec(
    struct micros_application_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct micros_application_pm_result *result
)
{
    size_t request_size;
    enum micros_spawn_request_build_error build_error;

    if (client == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    build_error = micros_spawn_request_build(
        client->page,
        sizeof(client->page),
        path,
        arguments,
        argument_count,
        environment,
        environment_count,
        NULL,
        0,
        &request_size
    );
    if (build_error != MICROS_SPAWN_REQUEST_BUILD_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_pm_image_call(
        client,
        MICROS_PM_MESSAGE_EXEC,
        0,
        0,
        request_size,
        result
    );
}

enum micros_application_client_error micros_application_fexec(
    struct micros_application_client *client,
    uint32_t descriptor,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct micros_application_pm_result *result
)
{
    size_t request_size;
    enum micros_spawn_request_build_error build_error;

    if (client == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    build_error = micros_spawn_request_build(
        client->page,
        sizeof(client->page),
        "/fexecve",
        arguments,
        argument_count,
        environment,
        environment_count,
        NULL,
        0,
        &request_size
    );
    if (build_error != MICROS_SPAWN_REQUEST_BUILD_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_pm_image_call(
        client,
        MICROS_PM_MESSAGE_EXEC,
        MICROS_PM_EXEC_FLAG_FD,
        descriptor,
        request_size,
        result
    );
}

static bool application_client_pm_fork_result_is_valid(
    const struct micros_ipc_message *message,
    struct micros_application_pm_result *result,
    uint64_t *child_self_pid
)
{
    struct micros_application_pm_result candidate;
    int32_t service_result = (int32_t)application_client_read_u32(
        &message->payload[8]
    );
    uint64_t self_pid = application_client_read_u64(&message->payload[32]);

    if (
        message->source != micros_application_pm_endpoint
        || message->type != MICROS_PM_MESSAGE_RESULT
        || message->reply_token != 0
        || application_client_read_u32(&message->payload[0])
            != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message->payload[4])
            != MICROS_PM_MESSAGE_FORK
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message->payload[12]) != 0
        || !application_client_bytes_zero(&message->payload[40], 8)
    ) {
        return false;
    }
    candidate.result = (enum micros_pm_result)service_result;
    candidate.pid = application_client_read_u64(&message->payload[16]);
    candidate.exit_kind = (enum micros_pm_exit_kind)
        application_client_read_u32(&message->payload[24]);
    candidate.exit_code = (int32_t)application_client_read_u32(
        &message->payload[28]
    );
    if (
        candidate.exit_kind != MICROS_PM_EXIT_NONE
        || candidate.exit_code != 0
    ) {
        return false;
    }
    if (candidate.result != MICROS_PM_RESULT_OK) {
        if (candidate.pid != 0 || self_pid != 0) {
            return false;
        }
    } else if ((candidate.pid == 0) == (self_pid == 0)) {
        return false;
    }
    *result = candidate;
    *child_self_pid = self_pid;
    return true;
}

enum micros_application_client_error micros_application_fork(
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    uint64_t child_self_pid = 0;
    enum micros_application_client_error error;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_FORK;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!application_client_pm_fork_result_is_valid(
        &message,
        &candidate,
        &child_self_pid
    )) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (candidate.result == MICROS_PM_RESULT_OK && candidate.pid == 0) {
        micros_application_pid = child_self_pid;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_wait(
    uint64_t pid,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;

    if (pid == 0 || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_WAIT;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    application_client_write_u64(&message.payload[8], pid);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!application_client_pm_result_is_valid(
        &message,
        MICROS_PM_MESSAGE_WAIT,
        pid,
        &candidate
    )) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

static bool application_client_process_list_message(
    const struct micros_ipc_message *message,
    enum micros_pm_result *result,
    uint32_t *record_count
)
{
    int32_t service_result = (int32_t)application_client_read_u32(
        &message->payload[8]
    );
    uint64_t count = application_client_read_u64(
        &message->payload[16]
    );
    uint32_t size = application_client_read_u32(
        &message->payload[24]
    );
    uint32_t capacity = application_client_read_u32(
        &message->payload[28]
    );

    if (
        message->source != micros_application_pm_endpoint
        || message->type != MICROS_PM_MESSAGE_RESULT
        || message->reply_token != 0
        || application_client_read_u32(&message->payload[0])
            != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message->payload[4])
            != MICROS_PM_MESSAGE_PROCESS_LIST
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message->payload[12]) != 0
        || !application_client_bytes_zero(&message->payload[32], 16)
    ) {
        return false;
    }
    if (service_result != MICROS_PM_RESULT_OK) {
        if (count != 0 || size != 0 || capacity != 0) {
            return false;
        }
        *result = (enum micros_pm_result)service_result;
        *record_count = 0;
        return true;
    }
    if (
        count > MICROS_PM_PROCESS_RECORD_CAPACITY
        || size != MICROS_PM_PROCESS_RECORD_SIZE
        || capacity != MICROS_PM_PROCESS_RECORD_CAPACITY
    ) {
        return false;
    }
    *result = MICROS_PM_RESULT_OK;
    *record_count = (uint32_t)count;
    return true;
}

static enum micros_application_client_error application_client_fetch_process_list(
    struct micros_application_client *client,
    uint32_t list_flags,
    enum micros_pm_result *service_result_out,
    uint32_t *record_count_out
)
{
    struct micros_ipc_message message;
    enum micros_pm_result service_result;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    uint32_t record_count;
    bool revoked;

    application_client_clear(client->page, sizeof(client->page));
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)client->page,
            sizeof(client->page),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)client->page, sizeof(client->page), MICROS_GRANT_PERMISSION_WRITE
    );
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_PROCESS_LIST;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    application_client_write_u32(&message.payload[4], list_flags);
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(
        &message.payload[12],
        MICROS_PM_PROCESS_LIST_BUFFER_SIZE
    );
    error = application_client_pm_call(&message);
    revoked = micros_runtime_grant_revoke(grant)
        == MICROS_SYSCALL_ABI_OK;
    if (!revoked) {
        application_client_clear(client->page, sizeof(client->page));
        return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
    }
    if (
        error != MICROS_APPLICATION_CLIENT_OK
        || !application_client_process_list_message(
            &message,
            &service_result,
            &record_count
        )
    ) {
        application_client_clear(client->page, sizeof(client->page));
        return error != MICROS_APPLICATION_CLIENT_OK
            ? error
            : MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (
        service_result == MICROS_PM_RESULT_OK
        && !application_client_bytes_zero(
            &client->page[
                (size_t)record_count
                    * MICROS_PM_PROCESS_RECORD_SIZE
            ],
            sizeof(client->page)
                - (size_t)record_count
                    * MICROS_PM_PROCESS_RECORD_SIZE
        )
    ) {
        application_client_clear(client->page, sizeof(client->page));
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *service_result_out = service_result;
    *record_count_out = record_count;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_process_list(
    struct micros_application_client *client,
    struct micros_application_process_snapshot *snapshot,
    enum micros_pm_result *result
)
{
    enum micros_pm_result service_result;
    enum micros_application_client_error error;
    uint32_t record_count;

    if (client == NULL || snapshot == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    error = application_client_fetch_process_list(
        client,
        0,
        &service_result,
        &record_count
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    application_client_clear(snapshot, sizeof(*snapshot));
    snapshot->record_count = record_count;
    if (record_count != 0) {
        application_client_copy(
            snapshot->records,
            client->page,
            (size_t)record_count * MICROS_PM_PROCESS_RECORD_SIZE
        );
    }
    application_client_clear(client->page, sizeof(client->page));
    *result = service_result;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_system_process_list(
    struct micros_application_client *client,
    struct micros_application_system_process_snapshot *snapshot,
    enum micros_pm_result *result
)
{
    enum micros_pm_result service_result;
    enum micros_application_client_error error;
    uint32_t record_count;

    if (client == NULL || snapshot == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    error = application_client_fetch_process_list(
        client,
        MICROS_PM_PROCESS_LIST_FLAG_SYSTEM,
        &service_result,
        &record_count
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    application_client_clear(snapshot, sizeof(*snapshot));
    snapshot->record_count = record_count;
    if (record_count != 0) {
        application_client_copy(
            snapshot->records,
            client->page,
            (size_t)record_count * MICROS_PM_SYSTEM_RECORD_SIZE
        );
    }
    application_client_clear(client->page, sizeof(client->page));
    *result = service_result;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_getppid(
    struct micros_application_client *client,
    uint64_t *ppid,
    enum micros_pm_result *result
)
{
    enum micros_pm_result service_result;
    enum micros_application_client_error error;
    uint32_t record_count;
    uint64_t found_ppid = 1;

    if (client == NULL || ppid == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    error = application_client_fetch_process_list(
        client,
        0,
        &service_result,
        &record_count
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (service_result == MICROS_PM_RESULT_OK) {
        for (uint32_t i = 0; i < record_count; ++i) {
            struct micros_pm_process_snapshot_record record;

            application_client_copy(
                &record,
                &client->page[(size_t)i * MICROS_PM_PROCESS_RECORD_SIZE],
                sizeof(record)
            );
            if (record.pid == micros_application_pid) {
                found_ppid = record.parent_pid;
                break;
            }
        }
    }
    application_client_clear(client->page, sizeof(client->page));
    *ppid = found_ppid;
    *result = service_result;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_wait_flags(
    uint64_t pid,
    uint32_t flags,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;

    if (
        result == NULL
        || (flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0
        || (flags & MICROS_PM_WAIT_RUSAGE) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_WAIT;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], flags);
    application_client_write_u64(&message.payload[8], pid);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_WAIT,
            (flags & MICROS_PM_WAIT_PGID) != 0 ? 0 : pid, &candidate
        )
        || (candidate.result == MICROS_PM_RESULT_OK && candidate.pid == 0
            && (flags & MICROS_PM_WAIT_NOHANG) == 0)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_waitid(
    uint64_t selector,
    uint32_t flags,
    uint32_t *child_uid_out,
    bool *traced_stop_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;
    uint32_t wire_flags = flags | MICROS_PM_WAIT_WAITID;
    uint32_t uid = 0;
    uint32_t traced = 0;

    if (
        result == NULL
        || (wire_flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0
        || (wire_flags & MICROS_PM_WAIT_RUSAGE) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_WAIT;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], wire_flags);
    application_client_write_u64(&message.payload[8], selector);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    uid = application_client_read_u32(&message.payload[32]);
    traced = application_client_read_u32(&message.payload[36]);
    if (traced > 1U || !application_client_bytes_zero(&message.payload[40], 8)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&message.payload[32], 8);
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_WAIT,
            (wire_flags & MICROS_PM_WAIT_PGID) != 0 ? 0 : selector, &candidate
        )
        || (candidate.result == MICROS_PM_RESULT_OK && candidate.pid == 0
            && (wire_flags & MICROS_PM_WAIT_NOHANG) == 0)
        || ((candidate.result != MICROS_PM_RESULT_OK || candidate.pid == 0)
            && (uid != 0 || traced != 0))
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (child_uid_out != NULL) {
        *child_uid_out = uid;
    }
    if (traced_stop_out != NULL) {
        *traced_stop_out = traced != 0;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_kill(
    uint64_t target_pid,
    uint32_t signo,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;

    if (result == NULL || signo > MICROS_SIGNAL_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_KILL;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], signo);
    application_client_write_u64(&message.payload[8], target_pid);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!application_client_pm_result_is_valid(&message, MICROS_PM_MESSAGE_KILL, 0, &candidate)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_sigaction(
    uint32_t signo,
    uint32_t disposition,
    micros_signal_handler_t handler,
    uint64_t sa_mask,
    uint32_t sa_flags,
    struct micros_application_sigaction_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_sigaction_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;
    uint32_t packed;
    bool query_only = (sa_flags & MICROS_PM_SIGACTION_QUERY_ONLY) != 0;

    if (
        result == NULL
        || !micros_signal_is_valid(signo)
        || (sa_flags & ~(MICROS_SA_DEFINED_MASK | MICROS_PM_SIGACTION_QUERY_ONLY)) != 0
        || disposition > MICROS_SIG_CATCH
        || (sa_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (query_only) {
        if (
            (sa_flags & MICROS_SA_DEFINED_MASK) != 0
            || disposition != 0
            || handler != NULL
            || sa_mask != 0
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
    } else if (disposition == MICROS_SIG_CATCH) {
        if (handler == NULL) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
    } else if (handler != NULL || sa_mask != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGACTION;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], signo);
    application_client_write_u32(&message.payload[8], sa_flags);
    application_client_write_u32(&message.payload[12], disposition);
    if (!query_only && disposition == MICROS_SIG_CATCH) {
        application_client_write_u64(&message.payload[16], (uint64_t)(uintptr_t)handler);
        application_client_write_u64(
            &message.payload[24], (uint64_t)(uintptr_t)micros_application_sigreturn_trampoline
        );
        application_client_write_u64(&message.payload[32], sa_mask);
    }
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_SIGACTION
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || !application_client_bytes_zero(&message.payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    packed = application_client_read_u32(&message.payload[12]);
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    candidate.flags = packed & UINT32_C(0xffff);
    candidate.disposition = packed >> 16;
    candidate.handler_pc = application_client_read_u64(&message.payload[16]);
    candidate.restorer_pc = application_client_read_u64(&message.payload[24]);
    candidate.mask = application_client_read_u64(&message.payload[32]);
    if (service_result != MICROS_PM_RESULT_OK) {
        if (
            packed != 0
            || candidate.handler_pc != 0
            || candidate.restorer_pc != 0
            || candidate.mask != 0
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
    } else if (
        (candidate.flags & ~MICROS_SA_DEFINED_MASK) != 0
        || candidate.disposition > MICROS_SIG_CATCH
        || (candidate.mask & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (candidate.disposition != MICROS_SIG_CATCH
            && (candidate.handler_pc != 0
                || candidate.restorer_pc != 0
                || candidate.mask != 0))
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_sigprocmask(
    uint32_t how,
    uint64_t mask,
    struct micros_application_sigprocmask_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_sigprocmask_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        result == NULL
        || how > MICROS_SIG_SETMASK
        || (mask & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (how == MICROS_SIG_QUERY && mask != 0)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGPROCMASK;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], how);
    application_client_write_u64(&message.payload[8], mask);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_SIGPROCMASK
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[32], 16)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    candidate.old_mask = application_client_read_u64(&message.payload[16]);
    candidate.pending_mask = application_client_read_u64(&message.payload[24]);
    if (service_result != MICROS_PM_RESULT_OK) {
        if (candidate.old_mask != 0 || candidate.pending_mask != 0) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
    } else if (
        (candidate.old_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (candidate.pending_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_sigsuspend(
    uint64_t mask,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;

    if (result == NULL || (mask & ~MICROS_SIGNAL_ALL_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGSUSPEND;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u64(&message.payload[8], mask);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_SIGSUSPEND, 0, &candidate
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_sigqueue(
    uint64_t target_pid,
    uint32_t signo,
    int32_t si_code,
    uint64_t si_value,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    enum micros_application_client_error error;

    if (
        result == NULL
        || target_pid == 0
        || (signo != 0 && !micros_signal_is_valid(signo))
        || !micros_si_code_is_valid(si_code)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGQUEUE;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], signo);
    application_client_write_u32(&message.payload[8], (uint32_t)si_code);
    application_client_write_u64(&message.payload[16], target_pid);
    application_client_write_u64(&message.payload[24], si_value);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_SIGQUEUE, 0, &candidate
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_sigtimedwait(
    uint64_t wait_set,
    bool has_timeout,
    uint64_t timeout_sec,
    uint64_t timeout_nsec,
    struct micros_application_sigwait_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_sigwait_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        result == NULL
        || (wait_set & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (!has_timeout && (timeout_sec != 0 || timeout_nsec != 0))
        || (has_timeout
            && (timeout_nsec >= MICROS_CLOCK_NS_PER_SEC
                || timeout_sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
                || timeout_sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - timeout_nsec))
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(
        &message.payload[4], has_timeout ? MICROS_PM_SIGWAIT_HAS_TIMEOUT : 0U
    );
    application_client_write_u64(&message.payload[8], wait_set);
    application_client_write_u64(&message.payload[16], timeout_sec);
    application_client_write_u64(&message.payload[24], timeout_nsec);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_SIGTIMEDWAIT
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || !application_client_bytes_zero(&message.payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    if (candidate.result == MICROS_PM_RESULT_OK) {
        candidate.signo = application_client_read_u32(&message.payload[12]);
        candidate.si_code = (int32_t)application_client_read_u32(&message.payload[16]);
        candidate.si_pid = application_client_read_u32(&message.payload[20]);
        candidate.si_uid = application_client_read_u32(&message.payload[24]);
        candidate.si_value = application_client_read_u64(&message.payload[32]);
        if (
            !micros_signal_is_valid(candidate.signo)
            || !micros_si_code_is_valid(candidate.si_code)
            || application_client_read_u32(&message.payload[28]) != 0
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
    } else if (!application_client_bytes_zero(&message.payload[12], 28)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

void micros_application_sigreturn(uintptr_t frame_sp)
{
    struct micros_ipc_message message;

    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SIGRETURN;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u64(&message.payload[8], (uint64_t)frame_sp);
    application_client_pin_buffer(
        frame_sp, sizeof(struct micros_signal_frame), MICROS_GRANT_PERMISSION_READ
    );
    (void)application_client_pm_call(&message);
    __builtin_trap();
}

#if defined(__riscv)
__attribute__((naked)) void micros_application_sigreturn_trampoline(void)
{
    __asm__ volatile(
        "mv a0, sp\n"
        "tail micros_application_sigreturn\n"
    );
}
#else
void micros_application_sigreturn_trampoline(void)
{
    micros_application_sigreturn(0);
}
#endif

static enum micros_application_client_error application_client_pm_job_call(
    struct micros_ipc_message *message,
    struct micros_application_pm_result *result
)
{
    struct micros_application_pm_result candidate;
    uint32_t request_type = message->type;
    enum micros_application_client_error error;

    error = application_client_pm_call(message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!application_client_pm_result_is_valid(message, request_type, 0, &candidate)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_setpgid(
    uint64_t pid,
    uint64_t pgid,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SETPGID;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u64(&message.payload[8], pid);
    application_client_write_u64(&message.payload[16], pgid);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_getpgid(
    uint64_t pid,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GETPGID;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u64(&message.payload[8], pid);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_setsid(
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SETSID;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_getsid(
    uint64_t pid,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GETSID;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u64(&message.payload[8], pid);
    return application_client_pm_job_call(&message, result);
}

static enum micros_application_client_error call_terminal_descriptor(
    uint32_t command, uint32_t descriptor,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = command;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], descriptor);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_tcgetpgrp(
    uint32_t descriptor, struct micros_application_pm_result *result
)
{
    return call_terminal_descriptor(MICROS_PM_MESSAGE_TCGETPGRP, descriptor, result);
}

enum micros_application_client_error micros_application_tiocsctty(
    uint32_t descriptor, struct micros_application_pm_result *result
)
{
    return call_terminal_descriptor(MICROS_PM_MESSAGE_TIOCSCTTY, descriptor, result);
}

enum micros_application_client_error micros_application_tcsetpgrp(
    uint32_t descriptor,
    uint64_t pgid,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TCSETPGRP;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], descriptor);
    application_client_write_u64(&message.payload[8], pgid);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_kill_group(
    uint64_t pgid,
    uint32_t signo,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || signo > MICROS_SIGNAL_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_KILL;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], signo);
    application_client_write_u64(&message.payload[8], pgid);
    application_client_write_u32(&message.payload[16], MICROS_PM_KILL_TARGET_PGID);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_kill_all(
    uint32_t signo,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || signo > MICROS_SIGNAL_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_KILL;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], signo);
    application_client_write_u32(&message.payload[16], MICROS_PM_KILL_TARGET_ALL);
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_wait_pgid(
    uint64_t pgid,
    uint32_t flags,
    struct micros_application_pm_result *result
)
{
    if ((flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return micros_application_wait_flags(pgid, flags | MICROS_PM_WAIT_PGID, result);
}

enum micros_application_client_error micros_application_getcred(
    struct micros_application_cred_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_cred_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GETCRED;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_GETCRED
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || !application_client_bytes_zero(&message.payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    if (candidate.result == MICROS_PM_RESULT_OK) {
        candidate.ngroups = application_client_read_u32(&message.payload[12]);
        if (candidate.ngroups > MICROS_CRED_GROUPS_MAX) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        candidate.ruid = application_client_read_u32(&message.payload[16]);
        candidate.euid = application_client_read_u32(&message.payload[20]);
        candidate.suid = application_client_read_u32(&message.payload[24]);
        candidate.rgid = application_client_read_u32(&message.payload[28]);
        candidate.egid = application_client_read_u32(&message.payload[32]);
        candidate.sgid = application_client_read_u32(&message.payload[36]);
    } else if (!application_client_bytes_zero(&message.payload[12], 36)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

static enum micros_application_client_error application_client_pm_setid(
    uint32_t type,
    uint32_t mode,
    uint32_t a,
    uint32_t b,
    uint32_t c,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = type;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], mode);
    application_client_write_u32(&message.payload[8], a);
    if (mode >= MICROS_PM_CRED_SET_REUID) {
        application_client_write_u32(&message.payload[12], b);
    }
    if (mode == MICROS_PM_CRED_SET_RESUID) {
        application_client_write_u32(&message.payload[16], c);
    }
    return application_client_pm_job_call(&message, result);
}

enum micros_application_client_error micros_application_setuid(
    uint32_t uid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETUID, MICROS_PM_CRED_SET_UID, uid, 0, 0, result
    );
}

enum micros_application_client_error micros_application_seteuid(
    uint32_t euid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETUID, MICROS_PM_CRED_SET_EUID, euid, 0, 0, result
    );
}

enum micros_application_client_error micros_application_setreuid(
    uint32_t ruid,
    uint32_t euid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETUID, MICROS_PM_CRED_SET_REUID, ruid, euid, 0, result
    );
}

enum micros_application_client_error micros_application_setresuid(
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETUID, MICROS_PM_CRED_SET_RESUID, ruid, euid, suid, result
    );
}

enum micros_application_client_error micros_application_setgid(
    uint32_t gid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETGID, MICROS_PM_CRED_SET_GID, gid, 0, 0, result
    );
}

enum micros_application_client_error micros_application_setegid(
    uint32_t egid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETGID, MICROS_PM_CRED_SET_EGID, egid, 0, 0, result
    );
}

enum micros_application_client_error micros_application_setregid(
    uint32_t rgid,
    uint32_t egid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETGID, MICROS_PM_CRED_SET_REGID, rgid, egid, 0, result
    );
}

enum micros_application_client_error micros_application_setresgid(
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct micros_application_pm_result *result
)
{
    return application_client_pm_setid(
        MICROS_PM_MESSAGE_SETGID, MICROS_PM_CRED_SET_RESGID, rgid, egid, sgid, result
    );
}

enum micros_application_client_error micros_application_getgroups(
    struct micros_application_groups_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_groups_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GROUPS;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_GROUPS_GET);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_GROUPS
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    if (candidate.result == MICROS_PM_RESULT_OK) {
        candidate.ngroups = application_client_read_u32(&message.payload[12]);
        if (candidate.ngroups > MICROS_CRED_GROUPS_MAX) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        for (size_t i = 0; i < MICROS_CRED_GROUPS_MAX; ++i) {
            uint32_t g = application_client_read_u32(&message.payload[16 + i * 4]);

            if (i >= candidate.ngroups && g != 0) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            candidate.groups[i] = g;
        }
    } else if (!application_client_bytes_zero(&message.payload[12], 36)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_setgroups(
    uint32_t count,
    const uint32_t *groups,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || count > MICROS_CRED_GROUPS_MAX || (count > 0 && groups == NULL)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GROUPS;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_GROUPS_SET);
    application_client_write_u32(&message.payload[8], count);
    for (uint32_t i = 0; i < count; ++i) {
        application_client_write_u32(&message.payload[12 + i * 4], groups[i]);
    }
    return application_client_pm_job_call(&message, result);
}

static enum micros_application_client_error application_client_pm_time_call(
    struct micros_ipc_message *message,
    struct micros_application_time_result *result
)
{
    uint32_t expected_type = message->type;
    struct micros_application_time_result candidate;
    enum micros_application_client_error error;
    int32_t service_result;

    error = application_client_pm_call(message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message->payload[8]);
    if (
        message->source != micros_application_pm_endpoint
        || message->type != MICROS_PM_MESSAGE_RESULT
        || message->reply_token != 0
        || application_client_read_u32(&message->payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message->payload[4]) != expected_type
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || !application_client_bytes_zero(&message->payload[32], 16)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(&candidate, sizeof(candidate));
    candidate.result = (enum micros_pm_result)service_result;
    candidate.value_u32 = application_client_read_u32(&message->payload[12]);
    candidate.sec = application_client_read_u64(&message->payload[16]);
    candidate.nsec = application_client_read_u64(&message->payload[24]);
    if (
        service_result != MICROS_PM_RESULT_OK
        && !(expected_type == MICROS_PM_MESSAGE_NANOSLEEP
             && service_result == MICROS_PM_RESULT_INTERRUPTED)
        && (candidate.value_u32 != 0 || candidate.sec != 0 || candidate.nsec != 0)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

static bool application_clock_id_is_valid(uint32_t clock_id)
{
    return clock_id <= MICROS_CLOCK_THREAD_CPUTIME_ID
        || ((clock_id & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_PID_TAG
            && (clock_id & MICROS_CLOCK_ID_MASK) != 0U);
}

enum micros_application_client_error micros_application_clock_gettime(
    uint32_t clock_id,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || !application_clock_id_is_valid(clock_id)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_CLOCK;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_CLOCK_GETTIME);
    application_client_write_u32(&message.payload[8], clock_id);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_clock_settime(
    uint32_t clock_id,
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || clock_id != MICROS_CLOCK_REALTIME
        || nsec >= MICROS_CLOCK_NS_PER_SEC
        || sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
        || sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_CLOCK;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_CLOCK_SETTIME);
    application_client_write_u32(&message.payload[8], clock_id);
    application_client_write_u64(&message.payload[16], sec);
    application_client_write_u64(&message.payload[24], nsec);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_clock_getres(
    uint32_t clock_id,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || !application_clock_id_is_valid(clock_id)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_CLOCK;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_CLOCK_GETRES);
    application_client_write_u32(&message.payload[8], clock_id);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_clock_getcpuclockid(
    uint32_t pid,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || pid > MICROS_CLOCK_ID_MASK) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_CLOCK;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_CLOCK_GETCPUCLOCKID);
    application_client_write_u32(&message.payload[8], pid);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_clock_nanosleep(
    uint32_t clock_id,
    uint32_t flags,
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || (clock_id != MICROS_CLOCK_REALTIME && clock_id != MICROS_CLOCK_MONOTONIC)
        || (flags & ~MICROS_TIMER_ABSTIME) != 0
        || nsec >= MICROS_CLOCK_NS_PER_SEC
        || sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
        || sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_NANOSLEEP;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], clock_id);
    application_client_write_u32(&message.payload[8], flags);
    application_client_write_u64(&message.payload[16], sec);
    application_client_write_u64(&message.payload[24], nsec);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_nanosleep(
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
)
{
    return micros_application_clock_nanosleep(MICROS_CLOCK_REALTIME, 0, sec, nsec, result);
}

enum micros_application_client_error micros_application_alarm(
    uint32_t seconds,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_ITIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_ITIMER_ALARM);
    application_client_write_u32(&message.payload[8], MICROS_ITIMER_REAL);
    application_client_write_u64(&message.payload[16], (uint64_t)seconds * MICROS_CLOCK_NS_PER_SEC);
    error = application_client_pm_time_call(&message, result);
    if (error == MICROS_APPLICATION_CLIENT_OK && result->result == MICROS_PM_RESULT_OK) {
        uint64_t prev_ns = result->sec;

        if (prev_ns == 0) {
            result->value_u32 = 0;
        } else {
            uint64_t rem_sec = prev_ns / MICROS_CLOCK_NS_PER_SEC
                + ((prev_ns % MICROS_CLOCK_NS_PER_SEC) != 0 ? 1U : 0U);
            result->value_u32 = rem_sec > UINT32_MAX ? UINT32_MAX : (uint32_t)rem_sec;
        }
    }
    return error;
}

enum micros_application_client_error micros_application_setitimer(
    uint32_t which,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || which > MICROS_ITIMER_PROF
        || value_ns > (uint64_t)INT64_MAX
        || interval_ns > (uint64_t)INT64_MAX
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_ITIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_ITIMER_SET);
    application_client_write_u32(&message.payload[8], which);
    application_client_write_u64(&message.payload[16], value_ns);
    application_client_write_u64(&message.payload[24], interval_ns);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_getitimer(
    uint32_t which,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || which > MICROS_ITIMER_PROF) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_ITIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_ITIMER_GET);
    application_client_write_u32(&message.payload[8], which);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_timer_create_sival(
    uint32_t clock_id,
    uint32_t signo,
    uint64_t sival,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || (clock_id != MICROS_CLOCK_REALTIME && clock_id != MICROS_CLOCK_MONOTONIC)
        || (signo != 0 && signo != MICROS_TIMER_SIGEV_NONE && !micros_signal_is_valid(signo))
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_TIMER_CREATE);
    application_client_write_u32(&message.payload[8], clock_id);
    application_client_write_u32(&message.payload[12], signo);
    application_client_write_u64(&message.payload[24], sival);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_timer_create(
    uint32_t clock_id,
    uint32_t signo,
    struct micros_application_time_result *result
)
{
    return micros_application_timer_create_sival(clock_id, signo, 0, result);
}

enum micros_application_client_error micros_application_timer_settime(
    uint32_t timer_id,
    uint32_t flags,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || timer_id == 0
        || timer_id > UINT16_MAX
        || (flags & ~MICROS_TIMER_ABSTIME) != 0
        || value_ns > (uint64_t)INT64_MAX
        || interval_ns > (uint64_t)INT64_MAX
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_TIMER_SETTIME);
    application_client_write_u32(&message.payload[8], timer_id);
    application_client_write_u32(&message.payload[12], flags);
    application_client_write_u64(&message.payload[16], value_ns);
    application_client_write_u64(&message.payload[24], interval_ns);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_timer_gettime(
    uint32_t timer_id,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || timer_id == 0 || timer_id > UINT16_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_TIMER_GETTIME);
    application_client_write_u32(&message.payload[8], timer_id);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_timer_getoverrun(
    uint32_t timer_id,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || timer_id == 0 || timer_id > UINT16_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_TIMER_GETOVERRUN);
    application_client_write_u32(&message.payload[8], timer_id);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_timer_delete(
    uint32_t timer_id,
    struct micros_application_time_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || timer_id == 0 || timer_id > UINT16_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_TIMER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_TIMER_DELETE);
    application_client_write_u32(&message.payload[8], timer_id);
    return application_client_pm_time_call(&message, result);
}

enum micros_application_client_error micros_application_wait_rusage(
    uint64_t selector,
    uint32_t flags,
    struct micros_pm_rusage_snapshot *rusage_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    struct micros_pm_rusage_snapshot local_rusage;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    uint32_t wire_flags = flags & ~(uint32_t)MICROS_PM_WAIT_RUSAGE;

    if (result == NULL || (wire_flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (rusage_out == NULL) {
        return micros_application_wait_flags(selector, wire_flags, result);
    }
    application_client_clear(&local_rusage, sizeof(local_rusage));
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)&local_rusage,
            sizeof(local_rusage),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)&local_rusage, sizeof(local_rusage), MICROS_GRANT_PERMISSION_WRITE
    );
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_WAIT;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], wire_flags | MICROS_PM_WAIT_RUSAGE);
    application_client_write_u64(&message.payload[8], selector);
    application_client_write_u32(&message.payload[24], grant);
    error = application_client_pm_call(&message);
    if (micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_WAIT,
            (wire_flags & MICROS_PM_WAIT_PGID) != 0 ? 0 : selector,
            &candidate
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    if (candidate.result == MICROS_PM_RESULT_OK && candidate.pid != 0) {
        *rusage_out = local_rusage;
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_getrusage(
    uint32_t who,
    struct micros_pm_rusage_snapshot *rusage_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_pm_rusage_snapshot local_rusage;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        rusage_out == NULL
        || result == NULL
        || (who != MICROS_PM_RUSAGE_SELF && who != MICROS_PM_RUSAGE_CHILDREN)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&local_rusage, sizeof(local_rusage));
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)&local_rusage,
            sizeof(local_rusage),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)&local_rusage, sizeof(local_rusage), MICROS_GRANT_PERMISSION_WRITE
    );
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GETRUSAGE;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], who);
    application_client_write_u32(&message.payload[8], grant);
    error = application_client_pm_call(&message);
    if (micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_GETRUSAGE
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (result->result == MICROS_PM_RESULT_OK) {
        *rusage_out = local_rusage;
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_times(
    uint64_t *utime_ns,
    uint64_t *stime_ns,
    uint64_t *cutime_ns,
    uint64_t *cstime_ns,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        utime_ns == NULL || stime_ns == NULL
        || cutime_ns == NULL || cstime_ns == NULL || result == NULL
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_GETRUSAGE;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], MICROS_PM_RUSAGE_SELF);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_GETRUSAGE
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (result->result == MICROS_PM_RESULT_OK) {
        *utime_ns = application_client_read_u64(&message.payload[16]);
        *stime_ns = application_client_read_u64(&message.payload[24]);
        *cutime_ns = application_client_read_u64(&message.payload[32]);
        *cstime_ns = application_client_read_u64(&message.payload[40]);
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

static enum micros_application_client_error application_client_rlimit_call(
    uint32_t op,
    uint32_t resource,
    uint64_t in_cur,
    uint64_t in_max,
    uint64_t *cur_out,
    uint64_t *max_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL || resource > MICROS_PM_RLIMIT_MAX
        || (op == MICROS_PM_RLIMIT_SET && in_cur > in_max)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_RLIMIT;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], op);
    application_client_write_u32(&message.payload[8], resource);
    if (op == MICROS_PM_RLIMIT_SET) {
        application_client_write_u64(&message.payload[16], in_cur);
        application_client_write_u64(&message.payload[24], in_max);
    }
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_RLIMIT
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[32], 16)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (result->result == MICROS_PM_RESULT_OK) {
        if (cur_out != NULL) {
            *cur_out = application_client_read_u64(&message.payload[16]);
        }
        if (max_out != NULL) {
            *max_out = application_client_read_u64(&message.payload[24]);
        }
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_getrlimit(
    uint32_t resource,
    uint64_t *cur_out,
    uint64_t *max_out,
    struct micros_application_pm_result *result
)
{
    if (cur_out == NULL || max_out == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_rlimit_call(
        MICROS_PM_RLIMIT_GET, resource, 0, 0, cur_out, max_out, result
    );
}

enum micros_application_client_error micros_application_setrlimit(
    uint32_t resource,
    uint64_t cur,
    uint64_t max,
    struct micros_application_pm_result *result
)
{
    return application_client_rlimit_call(
        MICROS_PM_RLIMIT_SET, resource, cur, max, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_ptrace(
    uint32_t request,
    uint64_t pid,
    uint64_t addr,
    uint64_t data,
    struct micros_user_context *regs_io,
    uint64_t *word_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    struct micros_user_context local_regs;
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool uses_regs = (request == MICROS_PM_PTRACE_GETREGS || request == MICROS_PM_PTRACE_SETREGS);
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL || request > MICROS_PM_PTRACE_GETEVENTMSG) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (uses_regs) {
        uint32_t perm = request == MICROS_PM_PTRACE_GETREGS
            ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ;

        if (regs_io == NULL) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        if (request == MICROS_PM_PTRACE_SETREGS) {
            local_regs = *regs_io;
        } else {
            application_client_clear(&local_regs, sizeof(local_regs));
        }
        if (
            micros_runtime_grant_create(
                micros_application_pm_endpoint,
                (uintptr_t)&local_regs,
                sizeof(local_regs),
                perm,
                &grant
            ) != MICROS_SYSCALL_ABI_OK
            || grant == MICROS_GRANT_NONE
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
        }
        application_client_pin_buffer((uintptr_t)&local_regs, sizeof(local_regs), perm);
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_PTRACE;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], request);
    application_client_write_u64(&message.payload[8], pid);
    application_client_write_u64(&message.payload[16], addr);
    application_client_write_u64(&message.payload[24], data);
    if (uses_regs) {
        application_client_write_u32(&message.payload[32], grant);
    }
    error = application_client_pm_call(&message);
    if (uses_regs && micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_PTRACE
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[24], 24)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (result->result == MICROS_PM_RESULT_OK) {
        if (request == MICROS_PM_PTRACE_GETREGS) {
            *regs_io = local_regs;
        }
        if (word_out != NULL) {
            *word_out = application_client_read_u64(&message.payload[16]);
        }
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_shutdown(
    uint32_t action,
    uint32_t flags,
    uint32_t grace_ms,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || (action != MICROS_PM_SHUTDOWN_POWEROFF
            && action != MICROS_PM_SHUTDOWN_REBOOT
            && action != MICROS_PM_SHUTDOWN_HALT)
        || (flags & ~MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE) != 0
        || grace_ms > MICROS_PM_SHUTDOWN_GRACE_MAX_MS
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SHUTDOWN;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], action);
    application_client_write_u32(&message.payload[8], flags);
    application_client_write_u32(&message.payload[12], grace_ms);
    return application_client_pm_job_call(&message, result);
}

static enum micros_application_client_error application_client_load_info_flags(
    uint32_t flags,
    struct micros_load_info *info_out,
    struct micros_application_pm_result *result
)
{
    struct micros_load_info local_info;
    struct micros_ipc_message message;
    struct micros_application_pm_result candidate;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;

    if (info_out == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&local_info, sizeof(local_info));
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)&local_info,
            sizeof(local_info),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)&local_info, sizeof(local_info), MICROS_GRANT_PERMISSION_WRITE
    );
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_LOAD_INFO;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], flags);
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(&message.payload[12], MICROS_LOAD_INFO_SIZE);
    error = application_client_pm_call(&message);
    revoked = micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK;
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    if (
        !application_client_pm_result_is_valid(
            &message, MICROS_PM_MESSAGE_LOAD_INFO, 0, &candidate
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (candidate.result == MICROS_PM_RESULT_OK) {
        if (
            local_info.version != MICROS_LOAD_INFO_VERSION
            || local_info.size != MICROS_LOAD_INFO_SIZE
            || local_info.fixed_scale != MICROS_LOAD_FIXED_SCALE
            || local_info.history_capacity != MICROS_LOAD_HISTORY_SLOTS
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        *info_out = local_info;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_load_info(
    struct micros_load_info *info_out,
    struct micros_application_pm_result *result
)
{
    return application_client_load_info_flags(0U, info_out, result);
}

enum micros_application_client_error micros_application_sysconf_info(
    struct micros_load_info *info_out,
    struct micros_application_pm_result *result
)
{
    return application_client_load_info_flags(
        MICROS_PM_LOAD_INFO_FLAG_SYSCONF, info_out, result
    );
}

static enum micros_application_client_error application_client_priority_call(
    uint32_t op,
    uint32_t which,
    uint64_t who,
    int32_t nice_val,
    int32_t *nice_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        result == NULL
        || (op != MICROS_PM_PRIO_GET && op != MICROS_PM_PRIO_SET)
        || which > MICROS_PM_PRIO_USER
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_PRIORITY;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], op);
    application_client_write_u32(&message.payload[8], which);
    application_client_write_u32(
        &message.payload[12], op == MICROS_PM_PRIO_SET ? (uint32_t)nice_val : 0U
    );
    application_client_write_u64(&message.payload[16], who);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_PRIORITY
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[24], 24)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (service_result == MICROS_PM_RESULT_OK) {
        int64_t val = (int64_t)application_client_read_u64(&message.payload[16]);

        if (val < MICROS_PM_NICE_MIN || val > MICROS_PM_NICE_MAX) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        if (nice_out != NULL) {
            *nice_out = (int32_t)val;
        }
    } else if (!application_client_bytes_zero(&message.payload[16], 8)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_getpriority(
    uint32_t which,
    uint64_t who,
    int32_t *nice_out,
    struct micros_application_pm_result *result
)
{
    if (nice_out == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_priority_call(
        MICROS_PM_PRIO_GET, which, who, 0, nice_out, result
    );
}

enum micros_application_client_error micros_application_setpriority(
    uint32_t which,
    uint64_t who,
    int32_t value,
    struct micros_application_pm_result *result
)
{
    return application_client_priority_call(
        MICROS_PM_PRIO_SET, which, who, value, NULL, result
    );
}

static enum micros_application_client_error application_client_affinity_call(
    uint32_t op,
    uint64_t pid,
    uint64_t cpu_mask,
    uint64_t *mask_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (
        result == NULL
        || (op != MICROS_PM_AFFINITY_GET && op != MICROS_PM_AFFINITY_SET)
        || (op == MICROS_PM_AFFINITY_SET && cpu_mask == 0U)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_AFFINITY;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], op);
    application_client_write_u64(&message.payload[8], pid);
    application_client_write_u64(&message.payload[16], op == MICROS_PM_AFFINITY_SET ? cpu_mask : 0U);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_AFFINITY
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[24], 24)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (service_result == MICROS_PM_RESULT_OK) {
        uint64_t val = application_client_read_u64(&message.payload[16]);

        if (val == 0U) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        if (mask_out != NULL) {
            *mask_out = val;
        }
    } else if (!application_client_bytes_zero(&message.payload[16], 8)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_get_affinity(
    uint64_t pid,
    uint64_t *mask_out,
    struct micros_application_pm_result *result
)
{
    if (mask_out == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_affinity_call(
        MICROS_PM_AFFINITY_GET, pid, 0U, mask_out, result
    );
}

enum micros_application_client_error micros_application_set_affinity(
    uint64_t pid,
    uint64_t cpu_mask,
    uint64_t *effective_out,
    struct micros_application_pm_result *result
)
{
    return application_client_affinity_call(
        MICROS_PM_AFFINITY_SET, pid, cpu_mask, effective_out, result
    );
}

static size_t application_client_cstr_len(const char *s, size_t max_len)
{
    size_t n = 0;

    while (n < max_len && s[n] != '\0') {
        ++n;
    }
    return n;
}

static enum micros_application_client_error application_client_service_call(
    uint32_t op,
    const uint8_t *payload_buf,
    size_t payload_len,
    uint32_t arg0,
    uint32_t arg1,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    int32_t service_result;
    bool revoked;

    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint,
            (uintptr_t)payload_buf,
            payload_len,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)payload_buf, payload_len, MICROS_GRANT_PERMISSION_READ
    );
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SERVICE;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], op);
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(&message.payload[12], (uint32_t)payload_len);
    application_client_write_u32(&message.payload[16], arg0);
    application_client_write_u32(&message.payload[20], arg1);

    error = application_client_pm_call(&message);
    revoked = micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK;
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    service_result = (int32_t)application_client_read_u32(&message.payload[8]);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_read_u32(&message.payload[0]) != MICROS_PM_PROTOCOL_VERSION
        || application_client_read_u32(&message.payload[4]) != MICROS_PM_MESSAGE_SERVICE
        || service_result < MICROS_PM_RESULT_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || application_client_read_u32(&message.payload[12]) != 0
        || !application_client_bytes_zero(&message.payload[36], 12)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (service_result == MICROS_PM_RESULT_OK) {
        result->pid = application_client_read_u64(&message.payload[16]);
        if (status_out != NULL) {
            application_client_clear(status_out, sizeof(*status_out));
            status_out->pid = result->pid;
            status_out->rs_state = message.payload[24];
            status_out->restart_count = message.payload[25];
            status_out->max_restarts = message.payload[26];
            status_out->state_policy = message.payload[27];
            status_out->instance_id = application_client_read_u32(&message.payload[28]);
            status_out->endpoint = (micros_endpoint_t)application_client_read_u32(&message.payload[32]);
        }
    } else if (!application_client_bytes_zero(&message.payload[16], 20)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_service_up_hw(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    const struct micros_rs_hw_policy *hw_policy,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
)
{
    uint8_t buf[
        MICROS_PM_SERVICE_UP_HEADER_SIZE
        + MICROS_PM_SERVICE_CMDLINE_MAX
        + MICROS_PM_SERVICE_HW_POLICY_SIZE
    ];
    size_t label_len;
    size_t path_len;
    size_t pos = MICROS_PM_SERVICE_UP_HEADER_SIZE;
    size_t cmd_len;

    if (
        label == NULL
        || path == NULL
        || argv == NULL
        || result == NULL
        || argc == 0
        || argc > MICROS_PM_SERVICE_MAX_ARGC
        || max_restarts > 16U
        || state_policy > 1U
        || path[0] != '/'
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    label_len = application_client_cstr_len(label, 32U);
    if (label_len == 0 || label_len > 31U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    path_len = application_client_cstr_len(path, MICROS_PM_SERVICE_CMDLINE_MAX);
    if (path_len == 0 || path_len + 1U > MICROS_PM_SERVICE_CMDLINE_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(buf, sizeof(buf));
    for (size_t i = 0; i < label_len; ++i) {
        buf[i] = (uint8_t)label[i];
    }
    buf[32] = (uint8_t)label_len;
    buf[33] = (uint8_t)argc;
    for (size_t i = 0; i <= path_len; ++i) {
        buf[pos++] = (uint8_t)path[i];
    }
    for (size_t a = 0; a < argc; ++a) {
        size_t alen;

        if (argv[a] == NULL) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        alen = application_client_cstr_len(argv[a], MICROS_PM_SERVICE_CMDLINE_MAX);
        if (pos + alen + 1U > MICROS_PM_SERVICE_UP_HEADER_SIZE + MICROS_PM_SERVICE_CMDLINE_MAX) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        for (size_t i = 0; i <= alen; ++i) {
            buf[pos++] = (uint8_t)argv[a][i];
        }
    }
    cmd_len = pos - MICROS_PM_SERVICE_UP_HEADER_SIZE;
    buf[34] = (uint8_t)cmd_len;
    buf[35] = (uint8_t)(cmd_len >> 8);
    if (hw_policy != NULL) {
        const uint8_t *hw_bytes = (const uint8_t *)hw_policy;

        buf[36] = MICROS_PM_SERVICE_UP_HW_FLAG_PRESENT;
        for (size_t i = 0; i < sizeof(*hw_policy); ++i) {
            buf[pos++] = hw_bytes[i];
        }
    }
    return application_client_service_call(
        MICROS_PM_SERVICE_OP_UP,
        buf,
        pos,
        max_restarts,
        state_policy,
        status_out,
        result
    );
}

enum micros_application_client_error micros_application_service_up(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
)
{
    return micros_application_service_up_hw(
        label, path, argv, argc, max_restarts, state_policy, NULL, status_out, result
    );
}

enum micros_application_client_error micros_application_service_control(
    uint32_t op,
    const char *label,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
)
{
    uint8_t lbuf[32];
    size_t label_len;

    if (
        label == NULL
        || result == NULL
        || (op != MICROS_PM_SERVICE_OP_DOWN
            && op != MICROS_PM_SERVICE_OP_RESTART
            && op != MICROS_PM_SERVICE_OP_QUERY)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    label_len = application_client_cstr_len(label, 32U);
    if (label_len == 0 || label_len > 31U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(lbuf, sizeof(lbuf));
    for (size_t i = 0; i < label_len; ++i) {
        lbuf[i] = (uint8_t)label[i];
    }
    return application_client_service_call(
        op, lbuf, label_len, 0U, 0U, status_out, result
    );
}

enum micros_application_client_error micros_application_pm_sandbox(
    uint32_t op,
    uint32_t subflags,
    uint32_t promises,
    uint32_t exec_promises,
    uint32_t *flags_out,
    uint32_t *promises_out,
    uint32_t *exec_promises_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_SANDBOX;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], op);
    application_client_write_u32(&message.payload[8], subflags);
    application_client_write_u64(&message.payload[16], (uint64_t)promises);
    application_client_write_u64(&message.payload[24], (uint64_t)exec_promises);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_payload_read_u32(&message, 8);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_payload_read_u32(&message, 0) != MICROS_PM_PROTOCOL_VERSION
        || application_client_payload_read_u32(&message, 4) != MICROS_PM_MESSAGE_SANDBOX
        || service_result > MICROS_PM_RESULT_OK
        || service_result < MICROS_PM_RESULT_SANDBOX
        || application_client_payload_read_u32(&message, 12) != 0
        || !application_client_bytes_zero(&message.payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (service_result == MICROS_PM_RESULT_OK) {
        if (flags_out != NULL) {
            *flags_out = (uint32_t)application_client_payload_read_u64(&message, 16);
        }
        if (promises_out != NULL) {
            *promises_out = (uint32_t)application_client_payload_read_u64(&message, 24);
        }
        if (exec_promises_out != NULL) {
            *exec_promises_out = (uint32_t)application_client_payload_read_u64(&message, 32);
        }
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

static enum micros_application_client_error application_client_container_call(
    uint32_t sub_op,
    uint32_t arg0,
    uint32_t arg1,
    uint64_t val0,
    uint64_t val1,
    uint64_t *w0_out,
    uint64_t *w1_out,
    uint64_t *w2_out,
    struct micros_application_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;
    int32_t service_result;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_CONTAINER;
    application_client_write_u32(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], sub_op);
    application_client_write_u32(&message.payload[8], arg0);
    application_client_write_u32(&message.payload[12], arg1);
    application_client_write_u64(&message.payload[16], val0);
    application_client_write_u64(&message.payload[24], val1);
    error = application_client_pm_call(&message);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    service_result = (int32_t)application_client_payload_read_u32(&message, 8);
    if (
        message.source != micros_application_pm_endpoint
        || message.type != MICROS_PM_MESSAGE_RESULT
        || message.reply_token != 0
        || application_client_payload_read_u32(&message, 0) != MICROS_PM_PROTOCOL_VERSION
        || application_client_payload_read_u32(&message, 4) != MICROS_PM_MESSAGE_CONTAINER
        || service_result > MICROS_PM_RESULT_OK
        || service_result < MICROS_PM_RESULT_SANDBOX
        || application_client_payload_read_u32(&message, 12) != 0
        || !application_client_bytes_zero(&message.payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    application_client_clear(result, sizeof(*result));
    result->result = (enum micros_pm_result)service_result;
    if (service_result == MICROS_PM_RESULT_OK) {
        if (w0_out != NULL) {
            *w0_out = application_client_payload_read_u64(&message, 16);
        }
        if (w1_out != NULL) {
            *w1_out = application_client_payload_read_u64(&message, 24);
        }
        if (w2_out != NULL) {
            *w2_out = application_client_payload_read_u64(&message, 32);
        }
    }
    return MICROS_APPLICATION_CLIENT_OK;
}

static enum micros_application_client_error application_client_container_grant_call(
    uint32_t sub_op,
    void *buf,
    size_t len,
    uint32_t perm,
    uint64_t val0,
    uint64_t *w0_out,
    uint64_t *w1_out,
    uint64_t *w2_out,
    struct micros_application_pm_result *result
)
{
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;

    if (buf == NULL || len == 0U || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (
        micros_runtime_grant_create(
            micros_application_pm_endpoint, (uintptr_t)buf, len, perm, &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer((uintptr_t)buf, len, perm);
    error = application_client_container_call(
        sub_op, grant, (uint32_t)len, val0, 0U, w0_out, w1_out, w2_out, result
    );
    revoked = micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK;
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    return revoked ? MICROS_APPLICATION_CLIENT_OK : MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
}

enum micros_application_client_error micros_application_container_unshare(
    uint32_t clone_flags,
    struct micros_application_pm_result *result
)
{
    if (clone_flags == 0U || (clone_flags & ~MICROS_CLONE_DEFINED_MASK) != 0U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_container_call(
        MICROS_PM_CONTAINER_UNSHARE, clone_flags, 0U, 0U, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_setns(
    uint32_t nstype,
    uint32_t ns_id,
    struct micros_application_pm_result *result
)
{
    uint32_t ns_cap = 0U;

    if (nstype == MICROS_CLONE_NEWNS) {
        ns_cap = MICROS_MNT_NS_CAPACITY;
    } else if (nstype == MICROS_CLONE_NEWUTS) {
        ns_cap = MICROS_UTS_NS_CAPACITY;
    } else if (nstype == MICROS_CLONE_NEWPID) {
        ns_cap = MICROS_PID_NS_CAPACITY;
    } else if (nstype == MICROS_CLONE_NEWNET) {
        ns_cap = MICROS_NET_NS_CAPACITY;
    } else {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (ns_id >= ns_cap) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return application_client_container_call(
        MICROS_PM_CONTAINER_SETNS, nstype, ns_id, 0U, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_get_info(
    struct micros_application_container_info *info_out,
    char *hostname_out,
    size_t hostname_cap,
    struct micros_application_pm_result *result
)
{
    uint64_t w0 = 0U, w1 = 0U, w2 = 0U;
    enum micros_application_client_error error;
    char hbuf[MICROS_UTS_HOSTNAME_MAX];

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (hostname_out != NULL && hostname_cap > 0U) {
        application_client_clear(hbuf, sizeof(hbuf));
        error = application_client_container_grant_call(
            MICROS_PM_CONTAINER_GET_INFO, hbuf, sizeof(hbuf),
            MICROS_GRANT_PERMISSION_WRITE, 0U, &w0, &w1, &w2, result
        );
        if (error == MICROS_APPLICATION_CLIENT_OK && result->result == MICROS_PM_RESULT_OK) {
            size_t i = 0U;
            while (i + 1U < hostname_cap && i < sizeof(hbuf) - 1U && hbuf[i] != '\0') {
                hostname_out[i] = hbuf[i];
                ++i;
            }
            hostname_out[i] = '\0';
        }
    } else {
        error = application_client_container_call(
            MICROS_PM_CONTAINER_GET_INFO, 0U, 0U, 0U, 0U, &w0, &w1, &w2, result
        );
    }
    if (error == MICROS_APPLICATION_CLIENT_OK && result->result == MICROS_PM_RESULT_OK
        && info_out != NULL) {
        application_client_clear(info_out, sizeof(*info_out));
        info_out->ns_pid = w0;
        info_out->ns_ppid = w1;
        info_out->uts_ns = (uint8_t)(w2 & UINT64_C(0xff));
        info_out->pid_ns = (uint8_t)((w2 >> 8) & UINT64_C(0xff));
        info_out->mnt_ns = (uint8_t)((w2 >> 16) & UINT64_C(0xff));
        info_out->cgroup_id = (uint8_t)((w2 >> 24) & UINT64_C(0xff));
        info_out->pending_pid_ns = (uint8_t)((w2 >> 32) & UINT64_C(0xff));
        info_out->hostname_len = (uint8_t)((w2 >> 40) & UINT64_C(0xff));
        info_out->net_ns = (uint8_t)((w2 >> 48) & UINT64_C(0xff));
    }
    return error;
}

enum micros_application_client_error micros_application_container_sethostname(
    const char *name,
    size_t len,
    struct micros_application_pm_result *result
)
{
    char hbuf[MICROS_UTS_HOSTNAME_MAX];

    if (name == NULL || len == 0U || len >= sizeof(hbuf) || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(hbuf, sizeof(hbuf));
    for (size_t i = 0U; i < len; ++i) {
        hbuf[i] = name[i];
    }
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_SETHOSTNAME, hbuf, len,
        MICROS_GRANT_PERMISSION_READ, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_cgroup_create(
    const char *name,
    struct micros_application_pm_result *result
)
{
    char nbuf[MICROS_CGROUP_NAME_MAX];
    size_t len;

    if (name == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    len = application_client_cstr_len(name, sizeof(nbuf));
    if (len == 0U || len >= sizeof(nbuf)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(nbuf, sizeof(nbuf));
    for (size_t i = 0U; i < len; ++i) {
        nbuf[i] = name[i];
    }
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_CGROUP_CREATE, nbuf, len,
        MICROS_GRANT_PERMISSION_READ, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_cgroup_delete(
    const char *name,
    struct micros_application_pm_result *result
)
{
    char nbuf[MICROS_CGROUP_NAME_MAX];
    size_t len;

    if (name == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    len = application_client_cstr_len(name, sizeof(nbuf));
    if (len == 0U || len >= sizeof(nbuf)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(nbuf, sizeof(nbuf));
    for (size_t i = 0U; i < len; ++i) {
        nbuf[i] = name[i];
    }
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_CGROUP_DELETE, nbuf, len,
        MICROS_GRANT_PERMISSION_READ, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_cgroup_set_limit(
    const char *name,
    uint32_t limit_kind,
    uint64_t value,
    struct micros_application_pm_result *result
)
{
    struct micros_cgroup_limit_wire wire;
    size_t len;

    if (name == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    len = application_client_cstr_len(name, sizeof(wire.name));
    if (len == 0U || len >= sizeof(wire.name)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&wire, sizeof(wire));
    for (size_t i = 0U; i < len; ++i) {
        wire.name[i] = name[i];
    }
    wire.limit_kind = limit_kind;
    wire.value = value;
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_CGROUP_SET_LIMIT, &wire, sizeof(wire),
        MICROS_GRANT_PERMISSION_READ, 0U, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_cgroup_attach(
    const char *name,
    uint64_t pid,
    struct micros_application_pm_result *result
)
{
    char nbuf[MICROS_CGROUP_NAME_MAX];
    size_t len;

    if (name == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    len = application_client_cstr_len(name, sizeof(nbuf));
    if (len == 0U || len >= sizeof(nbuf)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(nbuf, sizeof(nbuf));
    for (size_t i = 0U; i < len; ++i) {
        nbuf[i] = name[i];
    }
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_CGROUP_ATTACH, nbuf, len,
        MICROS_GRANT_PERMISSION_READ, pid, NULL, NULL, NULL, result
    );
}

enum micros_application_client_error micros_application_container_cgroup_query(
    struct micros_cgroup_snapshot *snapshot_out,
    struct micros_application_pm_result *result
)
{
    if (snapshot_out == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(snapshot_out, sizeof(*snapshot_out));
    return application_client_container_grant_call(
        MICROS_PM_CONTAINER_CGROUP_QUERY, snapshot_out, sizeof(*snapshot_out),
        MICROS_GRANT_PERMISSION_WRITE, 0U, NULL, NULL, NULL, result
    );
}
