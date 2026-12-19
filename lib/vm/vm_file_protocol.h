#ifndef VM_FILE_PROTOCOL_H
#define VM_FILE_PROTOCOL_H

#include "micros/grant.h"
#include "micros/vm_file.h"

struct vm_file_request {
    enum vm_file_command command;
    uint64_t serial;
    endpoint_t application;
    grant_t grant;
    enum vm_file_result result;
};

void vm_file_encode_request(
    struct ipc_message *message, const struct vm_file_request *request
);
bool vm_file_decode_request(
    const struct ipc_message *message, struct vm_file_request *request
);
void vm_file_encode_result(
    struct ipc_message *message, enum vm_file_command command,
    uint64_t serial, enum vm_file_result result
);
bool vm_file_decode_result(
    const struct ipc_message *message, endpoint_t source,
    const struct vm_file_request *request, enum vm_file_result *result
);

#endif
