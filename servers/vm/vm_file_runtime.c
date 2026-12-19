#include "servers/vm/vm_file_runtime.h"

#include "lib/runtime/raw_syscall.h"
#include "servers/vm/vm_internal.h"

static uint8_t file_page[VM_FILE_PAGE_SIZE];

static size_t file_application_slot(micros_endpoint_t application)
{
    return application & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1);
}

static micros_runtime_result_t file_page_syscall(enum vm_file_operation operation,
    micros_endpoint_t application, uint64_t physical, uintptr_t source)
{
    return micros_runtime_raw_syscall(operation, application, physical, source, 0, 0, 0,
        MICROS_SYSCALL_ABI_VM_FILE);
}

static bool file_record_matches_application(const struct micros_vm_state *state, micros_endpoint_t application)
{
    const struct vm_mapping_record *mapping = &state->mapping_records[file_application_slot(application)];

    return mapping->phase == VM_MAPPING_RECORD_ACTIVE
        && mapping->process_generation == application >> MICROS_ENDPOINT_SLOT_BITS;
}

static enum vm_file_result prepare_file(void *opaque, micros_endpoint_t application)
{
    const struct micros_vm_service *service = opaque;
    const struct micros_vm_state *state = service->state;
    size_t slot = file_application_slot(application);

    if (!file_record_matches_application(state, application) || state->file_pages[slot] != 0) {
        return VM_FILE_STATE;
    }
    return state->mapping_records[slot].entry_count == VM_MAPPING_ENTRY_CAPACITY
        ? VM_FILE_NO_SPACE : VM_FILE_OK;
}

static enum vm_file_result install_file(void *opaque, micros_endpoint_t application, micros_grant_t grant)
{
    struct micros_vm_service *service = opaque;
    struct micros_vm_state *state = service->state;
    size_t slot = file_application_slot(application);
    enum vm_core_error allocated;
    enum vm_file_result admission;
    micros_runtime_result_t status;
    uint64_t physical;
    uint64_t frame;

    if (state->phase != VM_LOADER_IDLE) {
        return VM_FILE_STATE;
    }
    admission = prepare_file(service, application);
    if (admission != VM_FILE_OK) {
        return admission;
    }
    status = micros_runtime_grant_copy_from(service->bindings.vfs, grant, 0,
        (uintptr_t)file_page, sizeof(file_page));
    if (status != MICROS_SYSCALL_ABI_OK) {
        vm_core_zero_bytes(file_page, sizeof(file_page));
        return VM_FILE_IO;
    }
    allocated = vm_core_reserve_file_frame(state, &physical);
    if (allocated == VM_CORE_ERROR_NO_SPACE) {
        vm_core_zero_bytes(file_page, sizeof(file_page));
        return VM_FILE_NO_SPACE;
    }
    if (allocated != VM_CORE_OK || !vm_core_physical_to_frame_index(state, physical, &frame)) {
        __builtin_trap();
    }
    status = file_page_syscall(VM_FILE_INSTALL_PAGE, application, physical,
        (uintptr_t)file_page);
    vm_core_zero_bytes(file_page, sizeof(file_page));
    if (status != MICROS_SYSCALL_ABI_OK) {
        vm_core_release_frame_prevalidated(state, frame);
        return status == MICROS_SYSCALL_ABI_CAPACITY ? VM_FILE_NO_SPACE : VM_FILE_STATE;
    }
    state->file_pages[slot] = physical;
    state->boot_info->frame_states[frame] = VM_LOCAL_FRAME_PROCESS_WIRED;
    return VM_FILE_OK;
}

static enum vm_file_result unmap_file(void *opaque, micros_endpoint_t application, bool exiting)
{
    struct micros_vm_service *service = opaque;
    struct micros_vm_state *state = service->state;
    size_t slot = file_application_slot(application);
    uint64_t physical = state->file_pages[slot];
    micros_runtime_result_t status;
    uint64_t frame;

    if (exiting && vm_state_is_frozen_fork_child(state, application)) {
        return VM_FILE_OK;
    }
    if (!file_record_matches_application(state, application)) {
        return VM_FILE_STATE;
    }
    if (physical == 0 && !exiting) {
        return VM_FILE_STATE;
    }
    if (physical != 0 && (!vm_core_physical_to_frame_index(state, physical, &frame)
        || state->boot_info->frame_states[frame] != VM_LOCAL_FRAME_PROCESS_WIRED)) {
        __builtin_trap();
    }
    status = file_page_syscall(exiting ? VM_FILE_RELEASE_EXIT_PAGE : VM_FILE_REMOVE_PAGE,
        application, physical, 0);
    if (status == MICROS_SYSCALL_ABI_STATE) {
        return VM_FILE_STATE;
    }
    if (status != MICROS_SYSCALL_ABI_OK) {
        __builtin_trap();
    }
    if (physical != 0) {
        state->file_pages[slot] = 0;
        vm_core_release_frame_prevalidated(state, frame);
    }
    return VM_FILE_OK;
}

bool vm_file_serve(
    struct micros_vm_service *service, struct vm_file_pending *pending,
    const struct micros_ipc_message *message
)
{
    const struct vm_file_backend backend = {
        .prepare = prepare_file, .install = install_file, .unmap = unmap_file,
    };
    struct vm_file_request request = {0};
    enum vm_file_result result = VM_FILE_MALFORMED;
    struct micros_ipc_message reply;
    bool notify = false;

    if (message->reply_token == 0) {
        return false;
    }
    if (vm_file_decode_request(message, &request)) {
        result = vm_file_handle(pending, service->bindings.vfs, message->source, &request,
                                      &backend, service, &notify);
    }
    vm_file_encode_result(&reply, request.command, request.serial, result);
    if (micros_runtime_reply(message->reply_token, &reply) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    return !notify || micros_runtime_notify(service->bindings.vfs, VM_FILE_NOTIFY_VFS) == MICROS_SYSCALL_ABI_OK;
}
