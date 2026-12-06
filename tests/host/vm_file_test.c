#include "servers/vm/vm_file.h"

#include <stdio.h>
#include <stdlib.h>

static const micros_endpoint_t vfs = 0x1005;
static const micros_endpoint_t application = 0x2007;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

struct test_context {
    size_t installs;
    size_t unmaps;
    bool capacity;
    bool mapped;
    bool stopped;
};

static enum micros_vm_file_result prepare(void *opaque, micros_endpoint_t endpoint)
{
    struct test_context *context = opaque;

    return endpoint == application && !context->mapped ? MICROS_VM_FILE_OK : MICROS_VM_FILE_STATE;
}

static enum micros_vm_file_result install(void *opaque, micros_endpoint_t endpoint, micros_grant_t grant)
{
    struct test_context *context = opaque;

    CHECK(endpoint == application && grant == 64);
    ++context->installs;
    if (context->capacity) {
        return MICROS_VM_FILE_NO_SPACE;
    }
    context->mapped = true;
    return MICROS_VM_FILE_OK;
}

static enum micros_vm_file_result unmap(void *opaque, micros_endpoint_t endpoint, bool exiting)
{
    struct test_context *context = opaque;

    ++context->unmaps;
    if (endpoint != application || (exiting ? !context->stopped : !context->mapped)) {
        return MICROS_VM_FILE_STATE;
    }
    context->mapped = false;
    return MICROS_VM_FILE_OK;
}

static void test_file_wire(void)
{
    const struct micros_vm_file_request request = {
        .command = MICROS_VM_FILE_COMPLETE, .serial = UINT64_C(0x100000001),
        .application = application, .grant = 64,
    };
    struct micros_vm_file_request decoded;
    struct micros_ipc_message message;
    enum micros_vm_file_result result;

    micros_vm_file_encode_request(&message, &request);
    CHECK(!micros_vm_file_decode_request(&message, &decoded));
    message.reply_token = 8;
    CHECK(micros_vm_file_decode_request(&message, &decoded));
    CHECK(decoded.command == request.command && decoded.serial == request.serial
        && decoded.application == application && decoded.grant == 64 && decoded.result == MICROS_VM_FILE_OK);
    message.payload[47] = 1;
    CHECK(!micros_vm_file_decode_request(&message, &decoded));
    micros_vm_file_encode_result(&message, request.command, request.serial, MICROS_VM_FILE_NO_SPACE);
    message.source = 0x1001;
    CHECK(micros_vm_file_decode_result(&message, 0x1001, &request, &result) && result == MICROS_VM_FILE_NO_SPACE);
    CHECK(!micros_vm_file_decode_result(&message, 0x2001, &request, &result));
    message.payload[8] = 2;
    CHECK(!micros_vm_file_decode_result(&message, 0x1001, &request, &result));
}

int main(void)
{
    const struct micros_vm_file_backend backend = {.prepare = prepare, .install = install, .unmap = unmap};
    struct micros_vm_file_pending pending = {0};
    struct test_context context = {0};
    struct micros_vm_file_request request = {
        .command = MICROS_VM_FILE_PREPARE, .serial = 1, .application = application,
    };
    bool notify;

    test_file_wire();
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && notify && context.installs == 0);
    request.serial = 2;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_BUSY && !notify);
    request.command = MICROS_VM_FILE_COMPLETE;
    request.grant = 64;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE && context.installs == 0);
    request.serial = 1;
    CHECK(micros_vm_file_handle(&pending, vfs, 0x2005, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_CALLER && context.installs == 0);
    request.application = 0x3007;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE && context.installs == 0);
    request.application = application;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && !notify && context.installs == 1);
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE && context.installs == 1);

    request = (struct micros_vm_file_request){
        .command = MICROS_VM_FILE_PREPARE, .serial = 2, .application = application,
    };
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE && !notify && context.installs == 1);
    const struct micros_vm_file_request remove = {.command = MICROS_VM_FILE_UNMAP, .application = application};
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &remove, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && context.unmaps == 1);
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && notify);
    request.command = MICROS_VM_FILE_COMPLETE;
    request.result = MICROS_VM_FILE_IO;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_IO && !notify && context.installs == 1);
    context.capacity = true;
    request = (struct micros_vm_file_request){
        .command = MICROS_VM_FILE_PREPARE, .serial = 3, .application = application,
    };
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && notify);
    request.command = MICROS_VM_FILE_COMPLETE;
    request.grant = 64;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_NO_SPACE && !notify && context.installs == 2);
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE && context.installs == 2);
    request = (struct micros_vm_file_request){
        .command = MICROS_VM_FILE_EXIT, .application = application,
    };
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE);
    context.stopped = true;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_OK && !context.mapped);
    request.application = 0x3007;
    CHECK(micros_vm_file_handle(&pending, vfs, vfs, &request, &backend, &context, &notify)
        == MICROS_VM_FILE_STATE);
    return EXIT_SUCCESS;
}
