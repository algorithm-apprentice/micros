#include "servers/vm/vm_file.h"

enum micros_vm_file_result micros_vm_file_handle(
    struct micros_vm_file_pending *pending, micros_endpoint_t vfs, micros_endpoint_t source,
    const struct micros_vm_file_request *request, const struct micros_vm_file_backend *backend,
    void *context, bool *notify
)
{
    *notify = false;
    if (source != vfs) {
        return MICROS_VM_FILE_CALLER;
    }
    switch (request->command) {
    case MICROS_VM_FILE_PREPARE: {
        enum micros_vm_file_result result;

        if (pending->serial != 0) {
            return MICROS_VM_FILE_BUSY;
        }
        if (request->serial <= pending->last_serial) {
            return MICROS_VM_FILE_STATE;
        }
        result = backend->prepare(context, request->application);
        if (result != MICROS_VM_FILE_OK) {
            return result;
        }
        pending->last_serial = request->serial;
        pending->serial = request->serial;
        pending->application = request->application;
        *notify = true;
        return MICROS_VM_FILE_OK;
    }
    case MICROS_VM_FILE_COMPLETE: {
        enum micros_vm_file_result result = request->result;

        if (pending->serial == 0 || pending->serial != request->serial
            || pending->application != request->application) {
            return MICROS_VM_FILE_STATE;
        }
        if (result == MICROS_VM_FILE_OK) {
            result = backend->install(context, request->application, request->grant);
        }
        pending->serial = 0;
        pending->application = 0;
        return result;
    }
    case MICROS_VM_FILE_UNMAP:
    case MICROS_VM_FILE_EXIT:
        if (pending->serial != 0 && pending->application == request->application) {
            return MICROS_VM_FILE_BUSY;
        }
        return backend->unmap(context, request->application, request->command == MICROS_VM_FILE_EXIT);
    default:
        return MICROS_VM_FILE_MALFORMED;
    }
}
