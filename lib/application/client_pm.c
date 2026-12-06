#include "lib/application/client_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/application_runtime.h"
#include "micros/grant.h"
#include "micros/runtime.h"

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
        || service_result < MICROS_PM_RESULT_DESCRIPTOR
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
    } else if (request_type == MICROS_PM_MESSAGE_SPAWN) {
        if (
            candidate.pid == 0
            || candidate.exit_kind != MICROS_PM_EXIT_NONE
            || candidate.exit_code != 0
        ) {
            return false;
        }
    } else if (
        request_type != MICROS_PM_MESSAGE_WAIT
        || candidate.pid != selected_pid
        || (
            candidate.exit_kind != MICROS_PM_EXIT_NORMAL
            && candidate.exit_kind != MICROS_PM_EXIT_FAULT
        )
    ) {
        return false;
    }
    *result = candidate;
    return true;
}

static enum micros_application_client_error
application_client_pm_image_call(
    struct micros_application_client *client,
    uint32_t message_type,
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
    message.type = message_type;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(
        &message.payload[12],
        (uint32_t)request_size
    );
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
        || service_result < MICROS_PM_RESULT_DESCRIPTOR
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
        || service_result < MICROS_PM_RESULT_DESCRIPTOR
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

enum micros_application_client_error micros_application_process_list(
    struct micros_application_client *client,
    struct micros_application_process_snapshot *snapshot,
    enum micros_pm_result *result
)
{
    struct micros_ipc_message message;
    enum micros_pm_result service_result;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    uint32_t record_count;
    bool revoked;

    if (client == NULL || snapshot == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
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
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_PM_MESSAGE_PROCESS_LIST;
    application_client_write_u32(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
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
