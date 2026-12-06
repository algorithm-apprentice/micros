#include "micros/vm_dynamic.h"

#include <stddef.h>
#include <stdint.h>

static void clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;

    for (size_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

static bool bytes_are_zero(const uint8_t *bytes, size_t start, size_t end)
{
    for (size_t i = start; i < end; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)read_u32_le(bytes)
        | ((uint64_t)read_u32_le(bytes + 4) << 32);
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value & 0xffU);
    bytes[1] = (uint8_t)((value >> 8) & 0xffU);
    bytes[2] = (uint8_t)((value >> 16) & 0xffU);
    bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}

static void write_u64_le(uint8_t *bytes, uint64_t value)
{
    write_u32_le(bytes, (uint32_t)(value & UINT32_MAX));
    write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

bool micros_vm_prot_is_valid(uint32_t prot)
{
    if ((prot & ~MICROS_VM_PROT_DEFINED_MASK) != 0) {
        return false;
    }
    if ((prot & MICROS_VM_PROT_WRITE) != 0 && (prot & MICROS_VM_PROT_READ) == 0) {
        return false;
    }
    if ((prot & MICROS_VM_PROT_WRITE) != 0 && (prot & MICROS_VM_PROT_EXEC) != 0) {
        return false;
    }
    return true;
}

void micros_vm_user_encode_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MMAP;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
    write_u32_le(&message->payload[24], prot);
    write_u32_le(&message->payload[28], flags);
}

void micros_vm_user_encode_munmap(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MUNMAP;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void micros_vm_user_encode_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MPROTECT;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
    write_u32_le(&message->payload[24], prot);
}

enum micros_vm_user_result micros_vm_user_decode_request(
    const struct micros_ipc_message *message,
    struct micros_vm_user_request *request
)
{
    uint32_t version;
    size_t zero_start;

    if (message == NULL || request == NULL) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    clear_bytes(request, sizeof(*request));
    if (
        message->type != MICROS_VM_MESSAGE_MMAP
        && message->type != MICROS_VM_MESSAGE_MUNMAP
        && message->type != MICROS_VM_MESSAGE_MPROTECT
    ) {
        return MICROS_VM_USER_RESULT_BAD_TYPE;
    }
    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_VM_DYNAMIC_PROTOCOL_VERSION) {
        return MICROS_VM_USER_RESULT_BAD_VERSION;
    }
    if (read_u32_le(&message->payload[4]) != 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    request->type = message->type;
    request->address = read_u64_le(&message->payload[8]);
    request->length = read_u64_le(&message->payload[16]);
    if (message->type == MICROS_VM_MESSAGE_MMAP) {
        request->prot = read_u32_le(&message->payload[24]);
        request->flags = read_u32_le(&message->payload[28]);
        zero_start = 32;
    } else if (message->type == MICROS_VM_MESSAGE_MPROTECT) {
        request->prot = read_u32_le(&message->payload[24]);
        zero_start = 28;
    } else {
        zero_start = 24;
    }
    if (!bytes_are_zero(message->payload, zero_start, sizeof(message->payload))) {
        clear_bytes(request, sizeof(*request));
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    return MICROS_VM_USER_RESULT_OK;
}

void micros_vm_user_encode_reply(
    uint32_t command,
    enum micros_vm_user_result result,
    uint64_t address,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_USER_RESULT;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], command);
    write_u32_le(&message->payload[8], (uint32_t)(int32_t)result);
    write_u64_le(&message->payload[16], address);
}

bool micros_vm_user_decode_reply(
    const struct micros_ipc_message *message,
    struct micros_vm_user_reply *reply
)
{
    int32_t raw_result;

    if (
        message == NULL
        || reply == NULL
        || message->type != MICROS_VM_MESSAGE_USER_RESULT
        || read_u32_le(&message->payload[0]) != MICROS_VM_DYNAMIC_PROTOCOL_VERSION
        || read_u32_le(&message->payload[12]) != 0
        || !bytes_are_zero(message->payload, 24, sizeof(message->payload))
    ) {
        return false;
    }
    raw_result = (int32_t)read_u32_le(&message->payload[8]);
    if (raw_result > MICROS_VM_USER_RESULT_OK || raw_result < MICROS_VM_USER_RESULT_NOT_MAPPED) {
        return false;
    }
    reply->command = read_u32_le(&message->payload[4]);
    reply->result = (enum micros_vm_user_result)raw_result;
    reply->address = read_u64_le(&message->payload[16]);
    return true;
}
