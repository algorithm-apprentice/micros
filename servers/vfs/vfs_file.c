#include "servers/vfs/vfs_file.h"

#include "lib/vm/vm_file_protocol.h"
#include "micros/runtime.h"
#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

static uint32_t file_request_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | (uint32_t)data[1] << 8
        | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static bool request_vm(
    const struct micros_vfs_state *state, const struct micros_vm_file_request *request,
    enum micros_vm_file_result *result
)
{
    struct micros_ipc_message message;

    micros_vm_file_encode_request(&message, request);
    return micros_runtime_call(state->vm_endpoint, &message) == MICROS_SYSCALL_ABI_OK
        && micros_vm_file_decode_result(&message, state->vm_endpoint, request, result);
}

static enum micros_vfs_result vm_file_application_result(enum micros_vm_file_result result)
{
    switch (result) {
    case MICROS_VM_FILE_OK: return MICROS_VFS_RESULT_OK;
    case MICROS_VM_FILE_STATE: return MICROS_VFS_RESULT_STATE;
    case MICROS_VM_FILE_BUSY: return MICROS_VFS_RESULT_BUSY;
    case MICROS_VM_FILE_NO_SPACE: return MICROS_VFS_RESULT_NO_SPACE;
    case MICROS_VM_FILE_IO: return MICROS_VFS_RESULT_IO;
    default: __builtin_trap();
    }
}

static bool reply_file_application(
    const struct micros_vfs_request *request, enum micros_vfs_result result,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_result_action response;

    vfs_prepare_result(request, result, &response);
    if (result == MICROS_VFS_RESULT_OK && request->type == MICROS_VFS_MESSAGE_MAP_FILE) {
        response.position = MICROS_VM_FILE_ADDRESS;
    }
    action->active = true;
    action->reply_token = response.reply_token;
    return micros_vfs_service_build_result(&response, &action->message) == MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_result validate_file_application(
    const struct micros_ipc_message *message, struct micros_vfs_request *request, uint64_t *file_offset
)
{
    const uint8_t *data = message->payload;

    if (file_request_u32(data) != MICROS_VFS_PROTOCOL_VERSION) {
        return MICROS_VFS_RESULT_BAD_VERSION;
    }
    if (message->type == MICROS_VFS_MESSAGE_UNMAP_FILE) {
        return vfs_bytes_are_zero(data + 4, 44) ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_MALFORMED;
    }
    if (!vfs_bytes_are_zero(data + 4, 4) || !vfs_bytes_are_zero(data + 12, 4)
        || !vfs_bytes_are_zero(data + 24, 24)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    request->descriptor = file_request_u32(data + 8);
    *file_offset = file_request_u32(data + 16) | (uint64_t)file_request_u32(data + 20) << 32;
    return *file_offset % MICROS_VM_FILE_PAGE_SIZE == 0
        ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_RANGE;
}

static bool start_file_mapping(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    const struct micros_vfs_request *request, size_t process, uint64_t offset,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_open_file *open_file;
    size_t open_slot;
    enum micros_vfs_result result = vfs_resolve_descriptor(
        state, process, request->descriptor, &open_slot, &open_file
    );

    if (result != MICROS_VFS_RESULT_OK) {
        return reply_file_application(request, result, action);
    }
    if (open_file->kind != MICROS_VFS_OBJECT_RAMFS || (open_file->access & MICROS_VFS_ACCESS_READ) == 0) {
        return reply_file_application(request, MICROS_VFS_RESULT_ACCESS, action);
    }
    const struct micros_vfs_vnode *node = &state->vnodes[open_file->vnode - 1];
    if (vfs_mode_is_directory(node->mode)) {
        return reply_file_application(request, MICROS_VFS_RESULT_IS_DIRECTORY, action);
    }
    if (offset >= node->size) {
        return reply_file_application(request, MICROS_VFS_RESULT_RANGE, action);
    }
    if (pending->application.reply_token != 0) {
        return reply_file_application(request, MICROS_VFS_RESULT_BUSY, action);
    }
    if (pending->last_serial == UINT64_MAX) {
        return reply_file_application(request, MICROS_VFS_RESULT_NO_SPACE, action);
    }
    const struct micros_vm_file_request vm_request = {
        .command = MICROS_VM_FILE_PREPARE, .application = request->source, .serial = pending->last_serial + 1,
    };
    enum micros_vm_file_result admission;

    if (!request_vm(state, &vm_request, &admission)) {
        return false;
    }
    if (admission != MICROS_VM_FILE_OK) {
        return reply_file_application(request, vm_file_application_result(admission), action);
    }
    pending->last_serial = vm_request.serial;
    vfs_copy_bytes(&pending->application, request, sizeof(pending->application));
    pending->file_offset = offset;
    pending->open_file = (uint16_t)(open_slot + 1);
    action->active = false;
    return true;
}

static bool dispatch_application_file(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    const struct micros_vfs_io *io,
    const struct micros_ipc_message *message, struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_request request;
    struct micros_vfs_result_action sb_action;
    uint64_t offset = 0;
    enum micros_vfs_result result;
    size_t process;

    vfs_zero_bytes(&request, sizeof(request));
    request.source = message->source;
    request.type = message->type;
    request.reply_token = message->reply_token;
    vfs_zero_bytes(&sb_action, sizeof(sb_action));
    result = validate_file_application(message, &request, &offset);

    if (message->reply_token == 0) {
        return false;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        return reply_file_application(&request, result, action);
    }
    if (!vfs_find_process(state, request.source, &process)) {
        return reply_file_application(&request, MICROS_VFS_RESULT_CALLER, action);
    }
    if (!vfs_sandbox_check_request(state, process, &request, io, &sb_action)) {
        return reply_file_application(&request, sb_action.result, action);
    }
    if (message->type == MICROS_VFS_MESSAGE_MAP_FILE) {
        return start_file_mapping(state, pending, &request, process, offset, action);
    }
    const struct micros_vm_file_request vm_request = {
        .command = MICROS_VM_FILE_UNMAP, .application = request.source,
    };
    enum micros_vm_file_result status;

    return request_vm(state, &vm_request, &status)
        && reply_file_application(&request, vm_file_application_result(status), action);
}

static bool read_file_page(
    struct micros_vfs_state *state, const struct micros_vfs_io *io,
    uint8_t page[MICROS_VM_FILE_PAGE_SIZE], const struct micros_vfs_vnode *node, uint64_t offset,
    enum micros_vm_file_result *result
)
{
    const uint32_t count = node->size - offset < MICROS_VM_FILE_PAGE_SIZE
        ? (uint32_t)(node->size - offset) : MICROS_VM_FILE_PAGE_SIZE;
    struct micros_vfs_ramfs_request read;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_backend_grant_result grant_result;
    bool called;
    bool is_tmpfs = vfs_node_is_tmpfs(node->node);

    vfs_zero_bytes(&read, sizeof(read));
    read.operation = MICROS_VFS_RAMFS_READ;
    read.node = node->node;
    read.file_offset = offset;
    read.file_size = node->size;
    read.count = count;
    vfs_zero_bytes(&response, sizeof(response));

    vfs_zero_bytes(page, MICROS_VM_FILE_PAGE_SIZE);
    if (is_tmpfs) {
        read.direct_buf = page;
        called = vfs_backend_call((struct micros_vfs_state *)state, io, &read, &response)
            == MICROS_VFS_BACKEND_OK;
        if (!called) {
            return false;
        }
    } else {
        grant_result = io->backend_grant_create(io->context, state->ramfs_endpoint,
            page, count, MICROS_GRANT_PERMISSION_WRITE, &read.grant);
        if (grant_result == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
            *result = MICROS_VM_FILE_NO_SPACE;
            return true;
        }
        if (grant_result != MICROS_VFS_BACKEND_GRANT_OK || read.grant == MICROS_GRANT_NONE || read.grant == 0) {
            return false;
        }
        called = io->ramfs_call(io->context, &read, &response) == MICROS_VFS_BACKEND_OK;
        if (vfs_revoke_backend_grant(io, read.grant) != MICROS_VFS_CORE_OK || !called) {
            return false;
        }
    }
    if (response.result != MICROS_RAMFS_RESULT_OK) {
        *result = response.failure == MICROS_VFS_RESULT_NO_SPACE ? MICROS_VM_FILE_NO_SPACE : MICROS_VM_FILE_IO;
        return response.failure != MICROS_VFS_RESULT_OK;
    }
    *result = MICROS_VM_FILE_OK;
    if (vfs_node_is_9p(state, node->node)) {
        return response.count <= count && response.position == offset + response.count
            && response.file_size <= vfs_node_file_size_limit(state, node->node)
            && response.node == 0 && response.mode == 0 && response.failure == MICROS_VFS_RESULT_OK;
    }
    return response.count == count && response.position == offset + count && response.file_size == node->size
        && response.node == 0 && response.mode == 0 && response.failure == MICROS_VFS_RESULT_OK;
}

static bool complete_file_mapping(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    const struct micros_vfs_io *io, uint8_t page[MICROS_VM_FILE_PAGE_SIZE],
    const struct micros_ipc_message *message,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vm_file_request complete = {
        .command = MICROS_VM_FILE_COMPLETE, .serial = pending->last_serial, .application = pending->application.source,
    };
    enum micros_vm_file_result result;
    const struct micros_vfs_open_file *open_file;
    const struct micros_vfs_vnode *node;
    bool called;

    size_t process;
    size_t open_slot;
    struct micros_vfs_open_file *resolved;

    if (state->client_page_owner != MICROS_VFS_PAGE_FREE
        || pending->application.reply_token == 0 || pending->open_file == 0 || message->reply_token != 0
        || message->payload[0] != MICROS_VM_FILE_NOTIFY_VFS || !vfs_bytes_are_zero(message->payload + 1, 47)
        || !vfs_find_process(state, pending->application.source, &process)
        || vfs_resolve_descriptor(state, process, pending->application.descriptor, &open_slot, &resolved)
            != MICROS_VFS_RESULT_OK || open_slot + 1 != pending->open_file) {
        return false;
    }
    open_file = resolved;
    node = &state->vnodes[open_file->vnode - 1];
    if (pending->file_offset >= node->size) {
        complete.result = MICROS_VM_FILE_IO;
    } else if (!read_file_page(state, io, page, node, pending->file_offset, &complete.result)) {
        return false;
    }
    if (complete.result == MICROS_VM_FILE_OK) {
        enum micros_vfs_backend_grant_result grant = io->backend_grant_create(io->context, state->vm_endpoint,
            page, MICROS_VM_FILE_PAGE_SIZE, MICROS_GRANT_PERMISSION_READ, &complete.grant);

        if (grant == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
            complete.result = MICROS_VM_FILE_NO_SPACE;
            complete.grant = 0;
        } else if (grant != MICROS_VFS_BACKEND_GRANT_OK || complete.grant == 0
            || complete.grant == MICROS_GRANT_NONE) {
            return false;
        }
    }
    called = request_vm(state, &complete, &result);
    if (complete.grant != 0 && vfs_revoke_backend_grant(io, complete.grant) != MICROS_VFS_CORE_OK) {
        return false;
    }
    vfs_zero_bytes(page, MICROS_VM_FILE_PAGE_SIZE);
    if (!called || !reply_file_application(&pending->application, vm_file_application_result(result), action)) {
        return false;
    }
    pending->file_offset = 0;
    pending->open_file = 0;
    vfs_zero_bytes(&pending->application, sizeof(pending->application));
    return true;
}

bool micros_vfs_file_handle(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    const struct micros_vfs_io *io, uint8_t page[MICROS_VM_FILE_PAGE_SIZE],
    const struct micros_ipc_message *message,
    struct micros_vfs_service_reply_action *action
)
{
    if (!vfs_state_header_is_valid(state) || !state->mfs_root
        || state->phase != MICROS_VFS_PHASE_MOUNTED) {
        return false;
    }
    if (message->type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION && message->source == state->vm_endpoint) {
        return complete_file_mapping(state, pending, io, page, message, action);
    }
    return dispatch_application_file(state, pending, io, message, action);
}

bool micros_vfs_file_release_process(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    micros_endpoint_t application
)
{
    const struct micros_vm_file_request request = {.command = MICROS_VM_FILE_EXIT, .application = application};
    enum micros_vm_file_result result;

    return (pending->application.reply_token == 0 || pending->application.source != application)
        && request_vm(state, &request, &result) && result == MICROS_VM_FILE_OK;
}
