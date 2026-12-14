#include "lib/application/client_internal.h"

#include "micros/application_runtime.h"
#include "micros/grant.h"
#include "micros/runtime.h"
#include "micros/vm_dynamic.h"

static enum micros_application_client_error call_vm_user(
    struct micros_ipc_message *message,
    uint32_t expected_command,
    struct micros_application_vm_result *result
)
{
    struct micros_vm_user_reply decoded;
    micros_runtime_result_t status;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    status = application_client_runtime_call(micros_application_vm_endpoint, message);
    if (status != MICROS_SYSCALL_ABI_OK) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    if (
        message->source != micros_application_vm_endpoint
        || message->reply_token != 0
        || !micros_vm_user_decode_reply(message, &decoded)
        || decoded.command != expected_command
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    result->result = decoded.result;
    result->address = decoded.address;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_mmap(address, length, prot, flags, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MMAP, result);
}

enum micros_application_client_error micros_application_munmap(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_munmap(address, length, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MUNMAP, result);
}

enum micros_application_client_error micros_application_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_mprotect(address, length, prot, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MPROTECT, result);
}

enum micros_application_client_error micros_application_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_mmap_backing(
        address, length, prot, flags, backing_key, object_page_offset, &message
    );
    return call_vm_user(&message, MICROS_VM_MESSAGE_MMAP, result);
}

enum micros_application_client_error micros_application_vm_populate_page(
    struct micros_application_client *client,
    uint64_t virtual_address,
    uint32_t flags,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;

    if (client == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (
        micros_runtime_grant_create(
            micros_application_vm_endpoint,
            (uintptr_t)client->page,
            sizeof(client->page),
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
    }
    application_client_pin_buffer(
        (uintptr_t)client->page, sizeof(client->page), MICROS_GRANT_PERMISSION_READ
    );
    micros_vm_user_encode_populate_page(virtual_address, grant, flags, &message);
    error = call_vm_user(&message, MICROS_VM_MESSAGE_POPULATE_PAGE, result);
    revoked = micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK;
    if (!revoked) {
        return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
    }
    return error;
}

enum micros_application_client_error micros_application_vm_msync_check(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_msync_check(address, length, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MSYNC_CHECK, result);
}

enum micros_application_client_error micros_application_vm_mlock(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_mlock(address, length, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MLOCK, result);
}

enum micros_application_client_error micros_application_vm_munlock(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_munlock(address, length, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MUNLOCK, result);
}

enum micros_application_client_error micros_application_vm_mlockall(
    uint32_t flags,
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_mlockall(flags, &message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MLOCKALL, result);
}

enum micros_application_client_error micros_application_vm_munlockall(
    struct micros_application_vm_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_user_encode_munlockall(&message);
    return call_vm_user(&message, MICROS_VM_MESSAGE_MUNLOCKALL, result);
}
