#ifndef MICROS_SERVERS_VM_FILE_H
#define MICROS_SERVERS_VM_FILE_H

#include "lib/vm/vm_file_protocol.h"

struct micros_vm_file_pending {
    uint64_t serial;
    uint64_t last_serial;
    micros_endpoint_t application;
};

struct micros_vm_file_backend {
    enum micros_vm_file_result (*prepare)(void *context, micros_endpoint_t application);
    enum micros_vm_file_result (*install)(
        void *context, micros_endpoint_t application, micros_grant_t grant
    );
    enum micros_vm_file_result (*unmap)(void *context, micros_endpoint_t application, bool exiting);
};

enum micros_vm_file_result micros_vm_file_handle(
    struct micros_vm_file_pending *pending, micros_endpoint_t vfs, micros_endpoint_t source,
    const struct micros_vm_file_request *request, const struct micros_vm_file_backend *backend,
    void *context, bool *notify
);

#endif
