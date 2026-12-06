#include "lib/application/client_internal.h"

#include "micros/application_runtime.h"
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
    status = micros_runtime_call(micros_application_vm_endpoint, message);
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
