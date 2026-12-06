#include "lib/application/client_internal.h"
#include "micros/vm_file.h"

#include "micros/application_runtime.h"
#include "micros/runtime.h"
#include "micros/spawn.h"

void application_client_clear(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

void application_client_copy(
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

bool application_client_bytes_zero(
    const uint8_t *bytes,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

uint32_t application_client_read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24;
}

uint64_t application_client_read_u64(const uint8_t *bytes)
{
    return application_client_read_u32(bytes)
        | (uint64_t)application_client_read_u32(bytes + 4) << 32;
}

void application_client_write_u32(
    uint8_t *bytes,
    uint32_t value
)
{
    size_t index;

    for (index = 0; index < 4; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

void application_client_write_u64(
    uint8_t *bytes,
    uint64_t value
)
{
    application_client_write_u32(bytes, (uint32_t)value);
    application_client_write_u32(
        bytes + 4,
        (uint32_t)(value >> 32)
    );
}

bool application_client_string_size(
    const char *string,
    size_t maximum,
    size_t *size
)
{
    size_t index;

    if (string == NULL || size == NULL || maximum == 0) {
        return false;
    }
    for (index = 0; index < maximum; ++index) {
        if (string[index] == '\0') {
            *size = index + 1;
            return true;
        }
    }
    return false;
}

enum micros_application_client_error application_client_pm_call(
    struct micros_ipc_message *message
)
{
    return micros_runtime_call(
        micros_application_pm_endpoint,
        message
    ) == MICROS_SYSCALL_ABI_OK
        ? MICROS_APPLICATION_CLIENT_OK
        : MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
}

static bool application_client_vfs_success_is_valid(
    uint32_t request_type,
    const struct micros_application_vfs_result *result
)
{
    switch (request_type) {
    case MICROS_VFS_MESSAGE_OPEN:
        return result->descriptor < MICROS_SPAWN_DESCRIPTOR_CAPACITY
            && result->mode != 0
            && result->count == 0
            && result->position == 0;
    case MICROS_VFS_MESSAGE_CLOSE:
    case MICROS_VFS_MESSAGE_MKDIR:
    case MICROS_VFS_MESSAGE_CHDIR:
    case MICROS_VFS_MESSAGE_UNMAP_FILE:
        return result->descriptor == 0
            && result->mode == 0
            && result->count == 0
            && result->position == 0;
    case MICROS_VFS_MESSAGE_MAP_FILE:
        return result->descriptor == 0 && result->mode == 0 && result->count == 0
            && result->position == MICROS_VM_FILE_ADDRESS;
    case MICROS_VFS_MESSAGE_READ:
    case MICROS_VFS_MESSAGE_WRITE:
        return result->descriptor == 0
            && result->mode == 0
            && result->count <= MICROS_VFS_TRANSFER_MAX;
    case MICROS_VFS_MESSAGE_GETDENTS:
        return result->descriptor == 0
            && result->mode == 0
            && result->count <= MICROS_VFS_TRANSFER_MAX
            && result->count % MICROS_VFS_DIRECTORY_RECORD_SIZE == 0;
    default:
        return false;
    }
}

enum micros_application_client_error application_client_vfs_call(
    struct micros_ipc_message *message,
    uint32_t request_type,
    struct micros_application_vfs_result *result
)
{
    struct micros_application_vfs_result candidate;
    int32_t service_result;

    if (
        message == NULL
        || result == NULL
        || micros_runtime_call(
            micros_application_vfs_endpoint,
            message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return message == NULL || result == NULL
            ? MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
            : MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    service_result = (int32_t)application_client_read_u32(
        &message->payload[8]
    );
    if (
        message->source != micros_application_vfs_endpoint
        || message->type != MICROS_VFS_MESSAGE_RESULT
        || message->reply_token != 0
        || application_client_read_u32(&message->payload[0])
            != MICROS_VFS_PROTOCOL_VERSION
        || application_client_read_u32(&message->payload[4])
            != request_type
        || service_result < MICROS_VFS_RESULT_IO
        || service_result > MICROS_VFS_RESULT_OK
        || application_client_read_u32(&message->payload[12]) != 0
        || !application_client_bytes_zero(&message->payload[40], 8)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }

    candidate.result = (enum micros_vfs_result)service_result;
    candidate.descriptor = application_client_read_u32(
        &message->payload[16]
    );
    candidate.mode = application_client_read_u32(
        &message->payload[20]
    );
    candidate.count = application_client_read_u64(
        &message->payload[24]
    );
    candidate.position = application_client_read_u64(
        &message->payload[32]
    );
    if (
        (
            candidate.result != MICROS_VFS_RESULT_OK
            && (
                candidate.descriptor != 0
                || candidate.mode != 0
                || candidate.count != 0
                || candidate.position != 0
            )
        )
        || (
            candidate.result == MICROS_VFS_RESULT_OK
            && !application_client_vfs_success_is_valid(
                request_type,
                &candidate
            )
        )
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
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
    struct micros_application_vfs_result write_result;
    uintptr_t page_start;
    uintptr_t page_end;
    uintptr_t source_start;
    size_t offset = 0;

    if (
        client == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || (count != 0 && bytes == NULL)
        || result == NULL
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (count == 0) {
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_APPLICATION_CLIENT_OK;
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
        while (offset < count) {
            size_t remaining = count - offset;
            enum micros_application_client_error error =
                application_client_write_staged(
                    client,
                    descriptor,
                    page_offset + offset,
                    remaining,
                    &write_result
                );

            if (error != MICROS_APPLICATION_CLIENT_OK) {
                return error;
            }
            if (write_result.result != MICROS_VFS_RESULT_OK) {
                *result = write_result.result;
                return MICROS_APPLICATION_CLIENT_OK;
            }
            if (
                write_result.count == 0
                || write_result.count > remaining
            ) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            offset += (size_t)write_result.count;
        }
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    while (offset < count) {
        size_t chunk = count - offset;
        size_t chunk_offset = 0;

        if (chunk > sizeof(client->page)) {
            chunk = sizeof(client->page);
        }
        application_client_copy(client->page, bytes + offset, chunk);
        while (chunk_offset < chunk) {
            size_t remaining = chunk - chunk_offset;
            enum micros_application_client_error error =
                application_client_write_staged(
                    client,
                    descriptor,
                    chunk_offset,
                    remaining,
                    &write_result
                );

            if (error != MICROS_APPLICATION_CLIENT_OK) {
                return error;
            }
            if (write_result.result != MICROS_VFS_RESULT_OK) {
                *result = write_result.result;
                return MICROS_APPLICATION_CLIENT_OK;
            }
            if (
                write_result.count == 0
                || write_result.count > remaining
            ) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            chunk_offset += (size_t)write_result.count;
        }
        offset += chunk;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_APPLICATION_CLIENT_OK;
}
