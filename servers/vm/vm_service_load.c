#include "servers/vm/vm_service_internal.h"
#include "servers/vm/vm_admission.h"
#include "lib/vm/vm_load_token.h"

static enum vm_service_error service_copy_inputs(
    struct micros_vm_service *service, const struct micros_vm_service_backend *backend,
    void *context, const struct vm_service_request *request, size_t *header_size_out
)
{
    struct micros_vm_state *state = service->state;
    size_t executable_size = (size_t)(request->arguments[2] >> 32);
    size_t request_size = (size_t)(request->arguments[3] >> 32);
    size_t header_size = executable_size < VM_ELF_HEADER_BYTES
        ? executable_size : VM_ELF_HEADER_BYTES;

    if (
        backend->copy_from(context, service->bindings.vfs,
                           (micros_grant_t)request->arguments[2], 0,
                           (uintptr_t)state->executable_header, header_size)
            != MICROS_SYSCALL_ABI_OK
    ) {
        vm_service_clear_bytes(state->executable_header, sizeof(state->executable_header));
        return VM_SERVICE_ERROR_INVARIANT;
    }
    if (
        backend->copy_from(context, service->bindings.vfs,
                           (micros_grant_t)request->arguments[3], 0,
                           (uintptr_t)state->request_bytes, request_size)
            != MICROS_SYSCALL_ABI_OK
    ) {
        vm_service_clear_bytes(state->executable_header, sizeof(state->executable_header));
        vm_service_clear_bytes(state->request_bytes, sizeof(state->request_bytes));
        return VM_SERVICE_ERROR_INVARIANT;
    }
    *header_size_out = header_size;
    return VM_SERVICE_OK;
}

static enum vm_service_error service_bind_load(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *context
)
{
    struct vm_load_begin_result result;
    struct micros_process_handle process;

    vm_service_clear_bytes(&result, sizeof(result));
    if (
        backend->load_begin(context, state->transaction.process_reservation_token, &result)
            != MICROS_SYSCALL_ABI_OK
        || result.version != VM_LOAD_BEGIN_RESULT_VERSION
        || result.size != VM_LOAD_BEGIN_RESULT_SIZE
        || result.reserved0 != 0 || result.reserved1 != 0 || result.load_token == 0
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    process.slot = result.process_slot;
    process.generation = result.process_generation;
    return vm_load_bind(state, process, result.load_token) == VM_CORE_OK
        ? VM_SERVICE_OK : VM_SERVICE_ERROR_INVARIANT;
}

static enum vm_service_error service_fill_pages(
    struct micros_vm_service *service, const struct micros_vm_service_backend *backend,
    void *context, micros_grant_t executable_grant
)
{
    struct micros_vm_state *state = service->state;
    uint32_t index;

    for (index = 0; index < state->transaction.page_count; ++index) {
        struct vm_load_page_action page;
        const uint8_t *image_bytes = NULL;
        uint8_t *scratch;

        if (vm_load_next_page(state, &page) != VM_CORE_OK) {
            return VM_SERVICE_ERROR_INVARIANT;
        }
        if (page.kind == VM_LOAD_PAGE_IMAGE && page.file_size != 0) {
            if (
                backend->copy_from(
                    context, service->bindings.vfs, executable_grant,
                    (size_t)page.file_offset, (uintptr_t)state->executable_page,
                    page.file_size
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                vm_service_clear_bytes(state->executable_page, sizeof(state->executable_page));
                return VM_SERVICE_ERROR_INVARIANT;
            }
            image_bytes = state->executable_page;
        }
        if (
            backend->scratch_map(context, state->transaction.load_token, &page)
                != MICROS_SYSCALL_ABI_OK
            || vm_load_scratch_mapped(state, page.page_index) != VM_CORE_OK
        ) {
            if (image_bytes != NULL) {
                vm_service_clear_bytes(state->executable_page, page.file_size);
            }
            return VM_SERVICE_ERROR_INVARIANT;
        }
        scratch = backend->scratch_page(context);
        if (
            vm_load_fill_scratch(
                state, page.page_index, image_bytes, page.file_size,
                scratch, MICROS_APPLICATION_STACK_PAGE_SIZE
            ) != VM_CORE_OK
            || backend->scratch_commit(context, state->transaction.load_token, &page)
                != MICROS_SYSCALL_ABI_OK
            || vm_load_scratch_committed(state, page.page_index) != VM_CORE_OK
        ) {
            if (image_bytes != NULL) {
                vm_service_clear_bytes(state->executable_page, page.file_size);
            }
            return VM_SERVICE_ERROR_INVARIANT;
        }
    }
    return VM_SERVICE_OK;
}

static enum vm_service_error service_freeze_load(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *context
)
{
    struct vm_freeze_plan plan;
    struct vm_load_freeze_plan input;
    struct vm_load_freeze_result output;
    size_t index;

    vm_service_clear_bytes(&input, sizeof(input));
    vm_service_clear_bytes(&output, sizeof(output));
    if (vm_load_freeze_plan(state, &plan) != VM_CORE_OK) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    input.version = VM_LOAD_FREEZE_PLAN_VERSION;
    input.size = VM_LOAD_FREEZE_PLAN_SIZE;
    input.load_token = plan.load_token;
    for (index = 0; index < VM_PAGE_TABLE_FRAME_COUNT; ++index) {
        input.table_frames[index] = plan.table_frames[index];
    }
    input.entry = plan.entry;
    input.stack_pointer = plan.stack_pointer;
    input.image_page_count = plan.image_page_count;
    input.data_page_count = plan.data_page_count;
    input.page_plan_digest = plan.page_plan_digest;
    if (
        backend->freeze(context, &input, &output) != MICROS_SYSCALL_ABI_OK
        || output.version != VM_LOAD_FREEZE_RESULT_VERSION
        || output.size != VM_LOAD_FREEZE_RESULT_SIZE
        || output.reserved[0] != 0 || output.reserved[1] != 0
        || vm_load_frozen(state, output.mapping_generation) != VM_CORE_OK
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    return VM_SERVICE_OK;
}

static enum vm_service_error service_prepare_result(
    enum vm_core_error error, enum vm_control_result *result
)
{
    switch (error) {
    case VM_CORE_OK:
        *result = VM_CONTROL_RESULT_OK;
        break;
    case VM_CORE_ERROR_NO_SPACE:
        *result = VM_CONTROL_RESULT_NO_SPACE;
        break;
    case VM_CORE_ERROR_EXECUTABLE:
        *result = VM_CONTROL_RESULT_EXECUTABLE;
        break;
    case VM_CORE_ERROR_TOO_BIG:
        *result = VM_CONTROL_RESULT_TOO_BIG;
        break;
    case VM_CORE_ERROR_REQUEST:
        *result = VM_CONTROL_RESULT_MALFORMED;
        break;
    case VM_CORE_ERROR_STATE:
        *result = VM_CONTROL_RESULT_STATE;
        break;
    default:
        return VM_SERVICE_ERROR_INVARIANT;
    }
    return VM_SERVICE_OK;
}

static enum vm_service_error service_fork_static(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *backend_context, const struct vm_service_request *request,
    enum vm_control_result *result, uint64_t outputs[4]
)
{
    uint64_t reservation = request->arguments[0];
    uint64_t child_pid = request->arguments[1];
    uint64_t parent_load_token = request->arguments[2];
    micros_endpoint_t parent_endpoint = (micros_endpoint_t)request->arguments[3];
    size_t parent_slot = vm_load_token_slot(parent_load_token);
    struct vm_fork_clone_plan clone_plan;
    struct vm_load_freeze_result freeze_output;
    enum vm_service_error error;

    vm_service_clear_bytes(&clone_plan, sizeof(clone_plan));
    vm_service_clear_bytes(&freeze_output, sizeof(freeze_output));
    if (
        state->phase != VM_LOADER_IDLE
        || parent_slot >= VM_MAPPING_RECORD_CAPACITY
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    if (!vm_core_record_headers_are_valid(state)) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    if (
        state->mapping_records[parent_slot].phase != VM_MAPPING_RECORD_ACTIVE
        || state->mapping_records[parent_slot].load_token != parent_load_token
        || ((state->mapping_records[parent_slot].process_generation << MICROS_ENDPOINT_SLOT_BITS)
            | state->mapping_records[parent_slot].process_slot) != parent_endpoint
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    error = service_prepare_result(
        vm_fork_load_prepare(state, reservation, child_pid, parent_load_token),
        result
    );
    if (error != VM_SERVICE_OK || *result != VM_CONTROL_RESULT_OK) {
        return error;
    }
    if (
        service_bind_load(state, backend, backend_context) != VM_SERVICE_OK
        || vm_fork_load_plan(state, parent_endpoint, &clone_plan) != VM_CORE_OK
        || backend->fork_clone_static(backend_context, &clone_plan, &freeze_output)
            != MICROS_SYSCALL_ABI_OK
        || freeze_output.version != VM_LOAD_FREEZE_RESULT_VERSION
        || freeze_output.size != VM_LOAD_FREEZE_RESULT_SIZE
        || freeze_output.reserved[0] != 0
        || freeze_output.reserved[1] != 0
        || vm_fork_load_frozen(state, freeze_output.mapping_generation) != VM_CORE_OK
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    outputs[0] = state->transaction.load_token;
    outputs[1] = state->transaction.mapping_generation;
    return VM_SERVICE_OK;
}

enum vm_service_error vm_service_load(
    struct micros_vm_service *service, const struct micros_vm_service_backend *backend,
    void *backend_context, const struct vm_service_request *request,
    enum vm_control_result *result, uint64_t outputs[4]
)
{
    struct micros_vm_state *state = service->state;
    struct micros_application_stack_values values = {
        .pm_endpoint = service->bindings.pm,
        .vfs_endpoint = service->bindings.vfs,
        .vm_endpoint = service->bindings.self,
        .pid = request->arguments[1],
    };
    size_t executable_size = (size_t)(request->arguments[2] >> 32);
    size_t request_size = (size_t)(request->arguments[3] >> 32);
    size_t header_size = 0;
    enum vm_service_error error;

    if (request->command == VM_CONTROL_FORK_STATIC) {
        return service_fork_static(state, backend, backend_context, request, result, outputs);
    }

    if (state->phase != VM_LOADER_IDLE) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    if (
        executable_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
        || request_size > sizeof(state->request_bytes)
    ) {
        *result = VM_CONTROL_RESULT_TOO_BIG;
        return VM_SERVICE_OK;
    }
    if (!vm_core_record_headers_are_valid(state)) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    error = service_copy_inputs(service, backend, backend_context, request, &header_size);
    if (error != VM_SERVICE_OK) {
        return error;
    }
    error = service_prepare_result(
        request->command == VM_CONTROL_EXEC_LOAD
            ? vm_exec_load_prepare(
                state, request->arguments[0], request->arguments[1],
                request->arguments[4],
                state->executable_header, header_size, executable_size,
                state->request_bytes, request_size, &values)
            : vm_load_prepare(
                state, request->arguments[0], request->arguments[1],
                state->executable_header, header_size, executable_size,
                state->request_bytes, request_size, &values),
        result
    );
    if (error != VM_SERVICE_OK || *result != VM_CONTROL_RESULT_OK) {
        return error;
    }
    if (
        service_bind_load(state, backend, backend_context) != VM_SERVICE_OK
        || service_fill_pages(service, backend, backend_context,
                              (micros_grant_t)request->arguments[2]) != VM_SERVICE_OK
        || service_freeze_load(state, backend, backend_context) != VM_SERVICE_OK
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    outputs[0] = state->transaction.load_token;
    outputs[1] = state->transaction.mapping_generation;
    outputs[2] = state->transaction.elf_plan.entry;
    outputs[3] = state->transaction.stack_plan.stack_pointer;
    return VM_SERVICE_OK;
}
