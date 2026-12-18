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

void micros_vm_user_encode_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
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
    write_u64_le(&message->payload[32], backing_key);
    write_u64_le(&message->payload[40], object_page_offset);
}

void micros_vm_user_encode_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct micros_ipc_message *message
)
{
    micros_vm_user_encode_mmap_backing(address, length, prot, flags, 0, 0, message);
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

void micros_vm_user_encode_populate_page_for(
    micros_endpoint_t target_endpoint,
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_POPULATE_PAGE;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], flags);
    write_u64_le(&message->payload[8], virtual_address);
    write_u32_le(&message->payload[16], grant);
    write_u32_le(&message->payload[20], target_endpoint);
    write_u64_le(&message->payload[24], backing_key);
    write_u64_le(&message->payload[32], file_page_index);
}

void micros_vm_user_encode_populate_page(
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    struct micros_ipc_message *message
)
{
    micros_vm_user_encode_populate_page_for(0, virtual_address, grant, flags, 0, 0, message);
}

void micros_vm_user_encode_msync_check(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MSYNC_CHECK;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void micros_vm_user_encode_authorize_shared(
    micros_endpoint_t caller_endpoint,
    uint64_t backing_key,
    uint32_t max_prot,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_AUTHORIZE_SHARED;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], caller_endpoint);
    write_u64_le(&message->payload[8], backing_key);
    write_u32_le(&message->payload[16], max_prot);
}

void micros_vm_user_encode_mlock(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MLOCK;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void micros_vm_user_encode_munlock(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MUNLOCK;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void micros_vm_user_encode_mlockall(
    uint32_t flags,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MLOCKALL;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[24], flags);
}

void micros_vm_user_encode_munlockall(
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_MUNLOCKALL;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
}

void micros_vm_user_encode_query_maps(
    micros_endpoint_t target_endpoint,
    uint32_t grant,
    uint32_t snapshot_size,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_QUERY_MAPS;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], target_endpoint);
    write_u32_le(&message->payload[8], grant);
    write_u32_le(&message->payload[12], snapshot_size);
}

void micros_vm_user_encode_aslr_ctl(
    uint32_t op,
    uint32_t mode,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_ASLR_CTL;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], op);
    write_u32_le(&message->payload[8], mode);
}

void micros_vm_user_encode_swap_ctl(
    uint32_t op,
    uint32_t grant_or_val,
    uint32_t length,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_SWAP_CTL;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], op);
    write_u32_le(&message->payload[8], grant_or_val);
    write_u32_le(&message->payload[12], length);
}

void micros_vm_user_encode_swap_ctl_chunk(
    uint32_t grant,
    uint32_t byte_length,
    uint32_t start_slot,
    uint32_t total_slots,
    struct micros_ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = MICROS_VM_MESSAGE_SWAP_CTL;
    write_u32_le(&message->payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], MICROS_VM_SWAP_CTL_LOAD_CHUNK);
    write_u32_le(&message->payload[8], grant);
    write_u32_le(&message->payload[12], byte_length);
    write_u32_le(&message->payload[16], start_slot);
    write_u32_le(&message->payload[20], total_slots);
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
        && message->type != MICROS_VM_MESSAGE_POPULATE_PAGE
        && message->type != MICROS_VM_MESSAGE_MSYNC_CHECK
        && message->type != MICROS_VM_MESSAGE_AUTHORIZE_SHARED
        && message->type != MICROS_VM_MESSAGE_MLOCK
        && message->type != MICROS_VM_MESSAGE_MUNLOCK
        && message->type != MICROS_VM_MESSAGE_MLOCKALL
        && message->type != MICROS_VM_MESSAGE_MUNLOCKALL
        && message->type != MICROS_VM_MESSAGE_QUERY_STATS
        && message->type != MICROS_VM_MESSAGE_QUERY_MAPS
        && message->type != MICROS_VM_MESSAGE_ASLR_CTL
        && message->type != MICROS_VM_MESSAGE_SWAP_CTL
    ) {
        return MICROS_VM_USER_RESULT_BAD_TYPE;
    }
    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_VM_DYNAMIC_PROTOCOL_VERSION) {
        return MICROS_VM_USER_RESULT_BAD_VERSION;
    }
    request->type = message->type;
    if (message->type == MICROS_VM_MESSAGE_POPULATE_PAGE) {
        request->flags = read_u32_le(&message->payload[4]);
        request->address = read_u64_le(&message->payload[8]);
        request->reserved = read_u32_le(&message->payload[16]);
        request->prot = read_u32_le(&message->payload[20]);
        request->backing_key = read_u64_le(&message->payload[24]);
        request->object_page_offset = read_u64_le(&message->payload[32]);
        zero_start = 40;
    } else if (message->type == MICROS_VM_MESSAGE_AUTHORIZE_SHARED) {
        request->reserved = read_u32_le(&message->payload[4]);
        request->backing_key = read_u64_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[16]);
        zero_start = 20;
    } else if (message->type == MICROS_VM_MESSAGE_QUERY_STATS) {
        request->reserved = read_u32_le(&message->payload[4]);
        request->prot = read_u32_le(&message->payload[8]);
        zero_start = 12;
    } else if (message->type == MICROS_VM_MESSAGE_QUERY_MAPS) {
        request->flags = read_u32_le(&message->payload[4]);
        request->reserved = read_u32_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[12]);
        zero_start = 16;
    } else if (message->type == MICROS_VM_MESSAGE_ASLR_CTL) {
        request->flags = read_u32_le(&message->payload[4]);
        request->prot = read_u32_le(&message->payload[8]);
        zero_start = 12;
    } else if (message->type == MICROS_VM_MESSAGE_SWAP_CTL) {
        request->flags = read_u32_le(&message->payload[4]);
        request->reserved = read_u32_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[12]);
        if (request->flags == MICROS_VM_SWAP_CTL_LOAD_CHUNK) {
            request->address = read_u32_le(&message->payload[16]);
            request->length = read_u32_le(&message->payload[20]);
            zero_start = 24;
        } else {
            zero_start = 16;
        }
    } else {
        if (read_u32_le(&message->payload[4]) != 0) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        request->address = read_u64_le(&message->payload[8]);
        request->length = read_u64_le(&message->payload[16]);
        if (message->type == MICROS_VM_MESSAGE_MMAP) {
            request->prot = read_u32_le(&message->payload[24]);
            request->flags = read_u32_le(&message->payload[28]);
            request->backing_key = read_u64_le(&message->payload[32]);
            request->object_page_offset = read_u64_le(&message->payload[40]);
            zero_start = 48;
        } else if (message->type == MICROS_VM_MESSAGE_MPROTECT) {
            request->prot = read_u32_le(&message->payload[24]);
            zero_start = 28;
        } else if (message->type == MICROS_VM_MESSAGE_MLOCKALL) {
            request->flags = read_u32_le(&message->payload[24]);
            zero_start = 28;
        } else {
            zero_start = 24;
        }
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
    if (raw_result > MICROS_VM_USER_RESULT_OK || raw_result < MICROS_VM_USER_RESULT_SANDBOX) {
        return false;
    }
    reply->command = read_u32_le(&message->payload[4]);
    reply->result = (enum micros_vm_user_result)raw_result;
    reply->address = read_u64_le(&message->payload[16]);
    return true;
}
