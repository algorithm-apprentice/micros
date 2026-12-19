#ifndef MICROS_SERVERS_VM_FILE_H
#define MICROS_SERVERS_VM_FILE_H

#include "lib/vm/vm_file_protocol.h"

struct vm_file_pending {
    uint64_t serial;
    uint64_t last_serial;
    endpoint_t application;
};

struct vm_file_backend {
    enum vm_file_result (*prepare)(void *context, endpoint_t application);
    enum vm_file_result (*install)(
        void *context, endpoint_t application, grant_t grant
    );
    enum vm_file_result (*unmap)(void *context, endpoint_t application, bool exiting);
};

enum vm_file_result vm_file_handle(
    struct vm_file_pending *pending, endpoint_t vfs, endpoint_t source,
    const struct vm_file_request *request, const struct vm_file_backend *backend,
    void *context, bool *notify
);

#endif
