#include "servers/vm/vm_file.h"

enum vm_file_result vm_file_handle(
    struct vm_file_pending *pending, micros_endpoint_t vfs, micros_endpoint_t source,
    const struct vm_file_request *request, const struct vm_file_backend *backend,
    void *context, bool *notify
)
{
    *notify = false;
    if (source != vfs) {
        return VM_FILE_CALLER;
    }
    switch (request->command) {
    case VM_FILE_PREPARE: {
        enum vm_file_result result;

        if (pending->serial != 0) {
            return VM_FILE_BUSY;
        }
        if (request->serial <= pending->last_serial) {
            return VM_FILE_STATE;
        }
        result = backend->prepare(context, request->application);
        if (result != VM_FILE_OK) {
            return result;
        }
        pending->last_serial = request->serial;
        pending->serial = request->serial;
        pending->application = request->application;
        *notify = true;
        return VM_FILE_OK;
    }
    case VM_FILE_COMPLETE: {
        enum vm_file_result result = request->result;

        if (pending->serial == 0 || pending->serial != request->serial
            || pending->application != request->application) {
            return VM_FILE_STATE;
        }
        if (result == VM_FILE_OK) {
            result = backend->install(context, request->application, request->grant);
        }
        pending->serial = 0;
        pending->application = 0;
        return result;
    }
    case VM_FILE_UNMAP:
    case VM_FILE_EXIT:
        if (pending->serial != 0 && pending->application == request->application) {
            return VM_FILE_BUSY;
        }
        return backend->unmap(context, request->application, request->command == VM_FILE_EXIT);
    default:
        return VM_FILE_MALFORMED;
    }
}
