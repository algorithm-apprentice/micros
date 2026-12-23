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

bool vm_prot_is_valid(uint32_t prot)
{
    if ((prot & ~VM_PROT_DEFINED_MASK) != 0) {
        return false;
    }
    if ((prot & VM_PROT_WRITE) != 0 && (prot & VM_PROT_READ) == 0) {
        return false;
    }
    if ((prot & VM_PROT_WRITE) != 0 && (prot & VM_PROT_EXEC) != 0) {
        return false;
    }
    return true;
}

void vm_user_encode_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MMAP;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
    write_u32_le(&message->payload[24], prot);
    write_u32_le(&message->payload[28], flags);
    write_u64_le(&message->payload[32], backing_key);
    write_u64_le(&message->payload[40], object_page_offset);
}

void vm_user_encode_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct ipc_message *message
)
{
    vm_user_encode_mmap_backing(address, length, prot, flags, 0, 0, message);
}

void vm_user_encode_munmap(
    uint64_t address,
    uint64_t length,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MUNMAP;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void vm_user_encode_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MPROTECT;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
    write_u32_le(&message->payload[24], prot);
}

void vm_user_encode_populate_page_for(
    endpoint_t target_endpoint,
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_POPULATE_PAGE;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], flags);
    write_u64_le(&message->payload[8], virtual_address);
    write_u32_le(&message->payload[16], grant);
    write_u32_le(&message->payload[20], target_endpoint);
    write_u64_le(&message->payload[24], backing_key);
    write_u64_le(&message->payload[32], file_page_index);
}

void vm_user_encode_populate_page(
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    struct ipc_message *message
)
{
    vm_user_encode_populate_page_for(0, virtual_address, grant, flags, 0, 0, message);
}

void vm_user_encode_msync_check(
    uint64_t address,
    uint64_t length,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MSYNC_CHECK;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void vm_user_encode_authorize_shared_ex(
    endpoint_t caller_endpoint,
    uint64_t backing_key,
    uint32_t max_prot,
    uint32_t auth_flags,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_AUTHORIZE_SHARED;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], caller_endpoint);
    write_u64_le(&message->payload[8], backing_key);
    write_u32_le(&message->payload[16], max_prot);
    write_u32_le(&message->payload[20], auth_flags);
}

void vm_user_encode_authorize_shared(
    endpoint_t caller_endpoint,
    uint64_t backing_key,
    uint32_t max_prot,
    struct ipc_message *message
)
{
    vm_user_encode_authorize_shared_ex(
        caller_endpoint, backing_key, max_prot, VM_AUTH_ALLOW_SHARED, message
    );
}

void vm_user_encode_mlock(
    uint64_t address,
    uint64_t length,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MLOCK;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void vm_user_encode_munlock(
    uint64_t address,
    uint64_t length,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MUNLOCK;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u64_le(&message->payload[8], address);
    write_u64_le(&message->payload[16], length);
}

void vm_user_encode_mlockall(
    uint32_t flags,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MLOCKALL;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[24], flags);
}

void vm_user_encode_munlockall(
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_MUNLOCKALL;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
}

void vm_user_encode_query_maps(
    endpoint_t target_endpoint,
    uint32_t grant,
    uint32_t snapshot_size,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_QUERY_MAPS;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], target_endpoint);
    write_u32_le(&message->payload[8], grant);
    write_u32_le(&message->payload[12], snapshot_size);
}

void vm_user_encode_aslr_ctl(
    uint32_t op,
    uint32_t mode,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_ASLR_CTL;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], op);
    write_u32_le(&message->payload[8], mode);
}

void vm_user_encode_swap_ctl(
    uint32_t op,
    uint32_t grant_or_val,
    uint32_t length,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_SWAP_CTL;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], op);
    write_u32_le(&message->payload[8], grant_or_val);
    write_u32_le(&message->payload[12], length);
}

void vm_user_encode_swap_ctl_chunk(
    uint32_t grant,
    uint32_t byte_length,
    uint32_t start_slot,
    uint32_t total_slots,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_SWAP_CTL;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], VM_SWAP_CTL_LOAD_CHUNK);
    write_u32_le(&message->payload[8], grant);
    write_u32_le(&message->payload[12], byte_length);
    write_u32_le(&message->payload[16], start_slot);
    write_u32_le(&message->payload[20], total_slots);
}

void vm_user_encode_pcache(
    uint32_t op,
    uint32_t grant,
    uint32_t slice_desc,
    uint64_t backing_key,
    uint64_t page_index,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_PCACHE;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], op);
    write_u32_le(&message->payload[8], grant);
    write_u32_le(&message->payload[12], slice_desc);
    write_u64_le(&message->payload[16], backing_key);
    write_u64_le(&message->payload[24], page_index);
}

enum vm_user_result vm_user_decode_request(
    const struct ipc_message *message,
    struct vm_user_request *request
)
{
    uint32_t version;
    size_t zero_start;

    if (message == NULL || request == NULL) {
        return VM_USER_RESULT_MALFORMED;
    }
    clear_bytes(request, sizeof(*request));
    if (
        message->type != VM_MESSAGE_MMAP
        && message->type != VM_MESSAGE_MUNMAP
        && message->type != VM_MESSAGE_MPROTECT
        && message->type != VM_MESSAGE_POPULATE_PAGE
        && message->type != VM_MESSAGE_MSYNC_CHECK
        && message->type != VM_MESSAGE_AUTHORIZE_SHARED
        && message->type != VM_MESSAGE_MLOCK
        && message->type != VM_MESSAGE_MUNLOCK
        && message->type != VM_MESSAGE_MLOCKALL
        && message->type != VM_MESSAGE_MUNLOCKALL
        && message->type != VM_MESSAGE_QUERY_STATS
        && message->type != VM_MESSAGE_QUERY_MAPS
        && message->type != VM_MESSAGE_ASLR_CTL
        && message->type != VM_MESSAGE_SWAP_CTL
        && message->type != VM_MESSAGE_PCACHE
    ) {
        return VM_USER_RESULT_BAD_TYPE;
    }
    version = read_u32_le(&message->payload[0]);
    if (version != VM_DYNAMIC_PROTOCOL_VERSION) {
        return VM_USER_RESULT_BAD_VERSION;
    }
    request->type = message->type;
    if (message->type == VM_MESSAGE_POPULATE_PAGE) {
        request->flags = read_u32_le(&message->payload[4]);
        request->address = read_u64_le(&message->payload[8]);
        request->reserved = read_u32_le(&message->payload[16]);
        request->prot = read_u32_le(&message->payload[20]);
        request->backing_key = read_u64_le(&message->payload[24]);
        request->object_page_offset = read_u64_le(&message->payload[32]);
        zero_start = 40;
    } else if (message->type == VM_MESSAGE_AUTHORIZE_SHARED) {
        request->reserved = read_u32_le(&message->payload[4]);
        request->backing_key = read_u64_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[16]);
        request->flags = read_u32_le(&message->payload[20]);
        zero_start = 24;
    } else if (message->type == VM_MESSAGE_QUERY_STATS) {
        request->reserved = read_u32_le(&message->payload[4]);
        request->prot = read_u32_le(&message->payload[8]);
        zero_start = 12;
    } else if (message->type == VM_MESSAGE_QUERY_MAPS) {
        request->flags = read_u32_le(&message->payload[4]);
        request->reserved = read_u32_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[12]);
        zero_start = 16;
    } else if (message->type == VM_MESSAGE_ASLR_CTL) {
        request->flags = read_u32_le(&message->payload[4]);
        request->prot = read_u32_le(&message->payload[8]);
        zero_start = 12;
    } else if (message->type == VM_MESSAGE_SWAP_CTL) {
        request->flags = read_u32_le(&message->payload[4]);
        request->reserved = read_u32_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[12]);
        if (request->flags == VM_SWAP_CTL_LOAD_CHUNK) {
            request->address = read_u32_le(&message->payload[16]);
            request->length = read_u32_le(&message->payload[20]);
            zero_start = 24;
        } else {
            zero_start = 16;
        }
    } else if (message->type == VM_MESSAGE_PCACHE) {
        request->flags = read_u32_le(&message->payload[4]);
        request->reserved = read_u32_le(&message->payload[8]);
        request->prot = read_u32_le(&message->payload[12]);
        request->backing_key = read_u64_le(&message->payload[16]);
        request->object_page_offset = read_u64_le(&message->payload[24]);
        zero_start = 32;
    } else {
        if (read_u32_le(&message->payload[4]) != 0) {
            return VM_USER_RESULT_MALFORMED;
        }
        request->address = read_u64_le(&message->payload[8]);
        request->length = read_u64_le(&message->payload[16]);
        if (message->type == VM_MESSAGE_MMAP) {
            request->prot = read_u32_le(&message->payload[24]);
            request->flags = read_u32_le(&message->payload[28]);
            request->backing_key = read_u64_le(&message->payload[32]);
            request->object_page_offset = read_u64_le(&message->payload[40]);
            zero_start = 48;
        } else if (message->type == VM_MESSAGE_MPROTECT) {
            request->prot = read_u32_le(&message->payload[24]);
            zero_start = 28;
        } else if (message->type == VM_MESSAGE_MLOCKALL) {
            request->flags = read_u32_le(&message->payload[24]);
            zero_start = 28;
        } else {
            zero_start = 24;
        }
    }
    if (!bytes_are_zero(message->payload, zero_start, sizeof(message->payload))) {
        clear_bytes(request, sizeof(*request));
        return VM_USER_RESULT_MALFORMED;
    }
    return VM_USER_RESULT_OK;
}

void vm_user_encode_reply(
    uint32_t command,
    enum vm_user_result result,
    uint64_t address,
    struct ipc_message *message
)
{
    clear_bytes(message, sizeof(*message));
    message->type = VM_MESSAGE_USER_RESULT;
    write_u32_le(&message->payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    write_u32_le(&message->payload[4], command);
    write_u32_le(&message->payload[8], (uint32_t)(int32_t)result);
    write_u64_le(&message->payload[16], address);
}

bool vm_user_decode_reply(
    const struct ipc_message *message,
    struct vm_user_reply *reply
)
{
    int32_t raw_result;

    if (
        message == NULL
        || reply == NULL
        || message->type != VM_MESSAGE_USER_RESULT
        || read_u32_le(&message->payload[0]) != VM_DYNAMIC_PROTOCOL_VERSION
        || read_u32_le(&message->payload[12]) != 0
        || !bytes_are_zero(message->payload, 24, sizeof(message->payload))
    ) {
        return false;
    }
    raw_result = (int32_t)read_u32_le(&message->payload[8]);
    if (raw_result > VM_USER_RESULT_OK || raw_result < VM_USER_RESULT_SANDBOX) {
        return false;
    }
    reply->command = read_u32_le(&message->payload[4]);
    reply->result = (enum vm_user_result)raw_result;
    reply->address = read_u64_le(&message->payload[16]);
    return true;
}
