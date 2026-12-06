#include "lib/application/client_internal.h"

#include "micros/application_runtime.h"
#include "micros/grant.h"
#include "micros/runtime.h"
#include "micros/spawn.h"
#include "micros/vm_file.h"

enum micros_application_client_error micros_application_map_file(
    uint32_t descriptor, uint64_t offset, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_MAP_FILE};

    if (result == NULL || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || offset % MICROS_VM_FILE_PAGE_SIZE != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(message.payload + 8, descriptor);
    application_client_write_u64(message.payload + 16, offset);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_MAP_FILE, result);
}

enum micros_application_client_error micros_application_unmap_file(
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_UNMAP_FILE};

    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_UNMAP_FILE, result);
}

static enum micros_application_client_error application_client_vfs_grant_call(
    struct micros_application_client *client,
    struct micros_ipc_message *message,
    uint32_t request_type,
    size_t page_offset,
    size_t grant_length,
    uint32_t permissions,
    struct micros_application_vfs_result *result
)
{
    struct micros_application_vfs_result candidate;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;

    if (
        page_offset > sizeof(client->page)
        || grant_length > sizeof(client->page) - page_offset
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (
        micros_runtime_grant_create(
            micros_application_vfs_endpoint,
            (uintptr_t)(client->page + page_offset),
            grant_length,
            permissions,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_write_u32(&message->payload[12], grant);
    error = application_client_vfs_call(
        message,
        request_type,
        &candidate
    );
    revoked = micros_runtime_grant_revoke(grant)
        == MICROS_SYSCALL_ABI_OK;
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    *result = candidate;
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
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    size_t path_size;
    bool revoked;

    if (
        client == NULL
        || result == NULL
        || !application_client_string_size(
            path,
            MICROS_VFS_PATH_MAX,
            &path_size
        )
        || path_size == 1
        || (flags & ~MICROS_VFS_OPEN_DEFINED_MASK) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_copy(client->page, path, path_size);
    if (
        micros_runtime_grant_create(
            micros_application_vfs_endpoint,
            (uintptr_t)client->page,
            path_size,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        application_client_clear(client->page, path_size);
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_OPEN;
    application_client_write_u32(
        &message.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    application_client_write_u32(&message.payload[8], grant);
    application_client_write_u32(
        &message.payload[12],
        (uint32_t)path_size
    );
    application_client_write_u32(&message.payload[24], flags);
    application_client_write_u32(&message.payload[28], mode);
    error = application_client_vfs_call(
        &message,
        MICROS_VFS_MESSAGE_OPEN,
        &candidate
    );
    revoked = micros_runtime_grant_revoke(grant)
        == MICROS_SYSCALL_ABI_OK;
    application_client_clear(client->page, path_size);
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_close(
    uint32_t descriptor,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || result == NULL
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_CLOSE;
    application_client_write_u32(
        &message.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    application_client_write_u32(
        &message.payload[8],
        descriptor
    );
    return application_client_vfs_call(
        &message,
        MICROS_VFS_MESSAGE_CLOSE,
        result
    );
}

static enum micros_application_client_error application_client_transfer(
    struct micros_application_client *client,
    uint32_t request_type,
    uint32_t descriptor,
    size_t page_offset,
    size_t count,
    uint32_t permissions,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || page_offset > sizeof(client->page)
        || count > sizeof(client->page) - page_offset
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = request_type;
    application_client_write_u32(
        &message.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    application_client_write_u32(
        &message.payload[8],
        descriptor
    );
    application_client_write_u32(
        &message.payload[24],
        (uint32_t)count
    );
    error = application_client_vfs_grant_call(
        client,
        &message,
        request_type,
        page_offset,
        count,
        permissions,
        &candidate
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        candidate.result == MICROS_VFS_RESULT_OK
        && candidate.count > count
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error application_client_write_staged(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t page_offset,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_WRITE,
        descriptor,
        page_offset,
        count,
        MICROS_GRANT_PERMISSION_READ,
        result
    );
}

enum micros_application_client_error micros_application_read(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, count);
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_READ,
        descriptor,
        0,
        count,
        MICROS_GRANT_PERMISSION_WRITE,
        result
    );
}

enum micros_application_client_error micros_application_write(
    struct micros_application_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    uintptr_t page_start;
    uintptr_t page_end;
    uintptr_t source_start;

    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || bytes == NULL
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    page_start = (uintptr_t)client->page;
    page_end = page_start + sizeof(client->page);
    source_start = (uintptr_t)bytes;
    if (source_start < page_start && (size_t)(page_start - source_start) < count) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (source_start >= page_start && source_start < page_end) {
        size_t page_offset = (size_t)(source_start - page_start);

        if (count > sizeof(client->page) - page_offset) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        return application_client_write_staged(
            client,
            descriptor,
            page_offset,
            count,
            result
        );
    }
    application_client_copy(client->page, bytes, count);
    return application_client_write_staged(
        client,
        descriptor,
        0,
        count,
        result
    );
}

enum micros_application_client_error micros_application_getdents(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, count);
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_GETDENTS,
        descriptor,
        0,
        count,
        MICROS_GRANT_PERMISSION_WRITE,
        result
    );
}
