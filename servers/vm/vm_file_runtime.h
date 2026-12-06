#ifndef MICROS_SERVERS_VM_FILE_RUNTIME_H
#define MICROS_SERVERS_VM_FILE_RUNTIME_H

#include "servers/vm/vm_file.h"
#include "servers/vm/vm_service_core.h"

bool micros_vm_file_serve(
    struct micros_vm_service *service, struct micros_vm_file_pending *pending,
    const struct micros_ipc_message *message
);

#endif
