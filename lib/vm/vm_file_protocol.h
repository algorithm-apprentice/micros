#ifndef MICROS_VM_FILE_PROTOCOL_H
#define MICROS_VM_FILE_PROTOCOL_H

#include "micros/grant.h"
#include "micros/vm_file.h"

struct micros_vm_file_request {
    enum micros_vm_file_command command;
    uint64_t serial;
    micros_endpoint_t application;
    micros_grant_t grant;
    enum micros_vm_file_result result;
};

void micros_vm_file_encode_request(
    struct micros_ipc_message *message, const struct micros_vm_file_request *request
);
bool micros_vm_file_decode_request(
    const struct micros_ipc_message *message, struct micros_vm_file_request *request
);
void micros_vm_file_encode_result(
    struct micros_ipc_message *message, enum micros_vm_file_command command,
    uint64_t serial, enum micros_vm_file_result result
);
bool micros_vm_file_decode_result(
    const struct micros_ipc_message *message, micros_endpoint_t source,
    const struct micros_vm_file_request *request, enum micros_vm_file_result *result
);

#endif
