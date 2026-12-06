#include "lib/vm/vm_file_protocol.h"

static uint32_t file_wire_read32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void file_wire_write32(uint8_t *bytes, uint32_t value)
{
    for (size_t byte = 0; byte < 4; ++byte) {
        bytes[byte] = (uint8_t)(value >> (8 * byte));
    }
}

static uint64_t file_wire_serial(const uint8_t *bytes)
{
    return (uint64_t)file_wire_read32(bytes + 8) | (uint64_t)file_wire_read32(bytes + 12) << 32;
}

static void file_wire_header(struct micros_ipc_message *message, uint32_t type,
                             enum micros_vm_file_command command, uint64_t serial)
{
    *message = (struct micros_ipc_message){.type = type};
    file_wire_write32(message->payload, 1);
    file_wire_write32(message->payload + 4, command);
    file_wire_write32(message->payload + 8, (uint32_t)serial);
    file_wire_write32(message->payload + 12, (uint32_t)(serial >> 32));
}

static bool file_wire_zero_tail(const struct micros_ipc_message *message, size_t offset)
{
    for (; offset < sizeof(message->payload); ++offset) {
        if (message->payload[offset] != 0) {
            return false;
        }
    }
    return true;
}

static bool file_wire_application_is_valid(micros_endpoint_t endpoint)
{
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;

    return (endpoint & slot_mask) < MICROS_PROCESS_CAPACITY && (endpoint >> MICROS_ENDPOINT_SLOT_BITS) != 0;
}

void micros_vm_file_encode_request(
    struct micros_ipc_message *message, const struct micros_vm_file_request *request
)
{
    file_wire_header(message, MICROS_VM_FILE_MESSAGE_CONTROL, request->command, request->serial);
    file_wire_write32(message->payload + 16, request->application);
    file_wire_write32(message->payload + 20, request->grant);
    file_wire_write32(message->payload + 24, (uint32_t)(int32_t)request->result);
}

bool micros_vm_file_decode_request(
    const struct micros_ipc_message *message, struct micros_vm_file_request *request
)
{
    const uint8_t *bytes = message->payload;
    struct micros_vm_file_request decoded = {
        .command = file_wire_read32(bytes + 4),
        .serial = file_wire_serial(bytes),
        .application = file_wire_read32(bytes + 16),
        .grant = file_wire_read32(bytes + 20),
        .result = (enum micros_vm_file_result)(int32_t)file_wire_read32(bytes + 24),
    };

    if (message->type != MICROS_VM_FILE_MESSAGE_CONTROL || message->reply_token == 0
        || file_wire_read32(bytes) != 1 || !file_wire_zero_tail(message, 28)
        || !file_wire_application_is_valid(decoded.application)) {
        return false;
    }
    switch (decoded.command) {
    case MICROS_VM_FILE_PREPARE:
        if (decoded.serial == 0 || decoded.grant != 0 || decoded.result != MICROS_VM_FILE_OK) {
            return false;
        }
        break;
    case MICROS_VM_FILE_COMPLETE:
        if (decoded.serial == 0 || (decoded.result == MICROS_VM_FILE_OK
            ? decoded.grant == 0 || decoded.grant == MICROS_GRANT_NONE
            : decoded.grant != 0 || (decoded.result != MICROS_VM_FILE_NO_SPACE
                && decoded.result != MICROS_VM_FILE_IO))) {
            return false;
        }
        break;
    case MICROS_VM_FILE_UNMAP:
    case MICROS_VM_FILE_EXIT:
        if (decoded.serial != 0 || decoded.grant != 0 || decoded.result != MICROS_VM_FILE_OK) {
            return false;
        }
        break;
    default:
        return false;
    }
    *request = decoded;
    return true;
}

void micros_vm_file_encode_result(
    struct micros_ipc_message *message, enum micros_vm_file_command command,
    uint64_t serial, enum micros_vm_file_result result
)
{
    file_wire_header(message, MICROS_VM_FILE_MESSAGE_RESULT, command, serial);
    file_wire_write32(message->payload + 16, (uint32_t)(int32_t)result);
}

bool micros_vm_file_decode_result(
    const struct micros_ipc_message *message, micros_endpoint_t source,
    const struct micros_vm_file_request *request, enum micros_vm_file_result *result
)
{
    int32_t status = (int32_t)file_wire_read32(message->payload + 16);

    if (message->source != source || message->reply_token != 0 || message->type != MICROS_VM_FILE_MESSAGE_RESULT
        || file_wire_read32(message->payload) != 1 || file_wire_read32(message->payload + 4) != request->command
        || file_wire_serial(message->payload) != request->serial || !file_wire_zero_tail(message, 20)
        || status < MICROS_VM_FILE_IO || status > MICROS_VM_FILE_OK) {
        return false;
    }
    *result = (enum micros_vm_file_result)status;
    return true;
}
