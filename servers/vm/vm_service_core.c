#include "servers/vm/vm_service_internal.h"
#include "servers/vm/vm_admission.h"
#include "lib/runtime/memory.h"
#include "lib/vm/vm_load_token.h"

#define VM_SERVICE_INITIALIZATION_MAGIC UINT64_C(0x564d5356434f5245)

/* ---- Byte & protocol codec helpers ---- */

void vm_service_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static uint64_t service_read_word(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}

static void service_write_word(uint8_t *bytes, uint64_t value)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static bool service_request_shape_is_valid(const struct vm_service_request *request)
{
    const uint64_t *arguments = request->arguments;

    if (request->command == VM_CONTROL_SYNC_RLIMIT) {
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[3] == 0 && arguments[4] == 0;
    }
    if (request->command == VM_CONTROL_SYNC_SANDBOX) {
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[1] <= UINT32_MAX
            && arguments[2] <= UINT32_MAX
            && arguments[3] == 0 && arguments[4] == 0;
    }
    if (request->command == VM_CONTROL_SYNC_CGROUP) {
        uint32_t sub_op = (uint32_t)(arguments[0] & UINT64_C(0xffffffff));
        return sub_op >= 1U && sub_op <= 4U && arguments[3] == 0 && arguments[4] == 0;
    }
    if (request->command == VM_CONTROL_UPDATE_BLK) {
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[1] == 0 && arguments[2] == 0
            && arguments[3] == 0 && arguments[4] == 0;
    }
    if (request->command == VM_CONTROL_COW_BREAK) {
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[1] != 0
            && arguments[2] == 0 && arguments[3] == 0 && arguments[4] == 0;
    }
    if (arguments[0] == 0 || arguments[1] == 0) {
        return false;
    }
    switch (request->command) {
    case VM_CONTROL_LOAD:
        return (uint32_t)arguments[2] != 0 && (arguments[2] >> 32) != 0
            && (uint32_t)arguments[3] != 0
            && (arguments[3] >> 32) >= SPAWN_REQUEST_SIZE_MIN
            && arguments[4] == 0;
    case VM_CONTROL_EXEC_LOAD:
        return (uint32_t)arguments[2] != 0 && (arguments[2] >> 32) != 0
            && (uint32_t)arguments[3] != 0
            && (arguments[3] >> 32) >= SPAWN_REQUEST_SIZE_MIN
            && arguments[4] != 0;
    case VM_CONTROL_ABORT_LOAD:
    case VM_CONTROL_COMMIT_LOAD:
        return arguments[2] != 0 && arguments[3] == 0 && arguments[4] == 0;
    case VM_CONTROL_EXIT_RELEASE:
        return arguments[2] != 0 && arguments[3] != 0 && arguments[4] == 0;
    case VM_CONTROL_EXEC_COMMIT:
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[2] != 0 && arguments[3] != 0 && arguments[4] != 0;
    case VM_CONTROL_FORK_STATIC:
        return arguments[2] != 0
            && arguments[3] <= UINT32_MAX
            && arguments[3] != ENDPOINT_NONE
            && arguments[3] != ENDPOINT_ANY
            && arguments[4] == 0;
    case VM_CONTROL_FORK_DYNAMIC:
        return arguments[0] <= UINT32_MAX
            && arguments[0] != ENDPOINT_NONE
            && arguments[0] != ENDPOINT_ANY
            && arguments[2] != 0 && arguments[3] != 0 && arguments[4] == 0;
    default:
        return false;
    }
}

static enum vm_control_result service_decode_request(
    const struct vm_service *service, const struct ipc_message *message,
    struct vm_service_request *request
)
{
    uint64_t header = service_read_word(&message->payload[0]);
    size_t index;

    request->command = (uint32_t)(header >> 32);
    if (message->source != service->bindings.pm) {
        return VM_CONTROL_RESULT_CALLER;
    }
    if (
        message->type != VM_MESSAGE_PM_CONTROL
        || (uint32_t)header != VM_CONTROL_PROTOCOL_VERSION
    ) {
        return VM_CONTROL_RESULT_MALFORMED;
    }
    for (index = 0; index < 5; ++index) {
        request->arguments[index] = service_read_word(&message->payload[(index + 1) * 8]);
    }
    return service_request_shape_is_valid(request)
        ? VM_CONTROL_RESULT_OK : VM_CONTROL_RESULT_MALFORMED;
}

static void service_build_reply(
    uint32_t command, enum vm_control_result result, const uint64_t outputs[4],
    struct ipc_message *reply
)
{
    struct ipc_message candidate;
    size_t index;

    vm_service_clear_bytes(&candidate, sizeof(candidate));
    candidate.source = ENDPOINT_NONE;
    candidate.type = VM_MESSAGE_PM_CONTROL_RESULT;
    service_write_word(&candidate.payload[0],
                       VM_CONTROL_PROTOCOL_VERSION | (uint64_t)command << 32);
    service_write_word(&candidate.payload[8], (uint32_t)result);
    if (result == VM_CONTROL_RESULT_OK) {
        for (index = 0; index < 4; ++index) {
            service_write_word(&candidate.payload[16 + index * 8], outputs[index]);
        }
    }
    (void)micros_runtime_memcpy(reply, &candidate, sizeof(*reply));
}

/* ---- Release, commit, exit, and control-sync handlers ---- */

static enum vm_service_error service_release_frozen(
    struct vm_state *state, const struct vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum vm_control_result *result
)
{
    uint64_t token = request->arguments[0];
    uint64_t generation = request->arguments[1];
    uint64_t pid = request->arguments[2];
    micros_runtime_result_t kernel_result;
    enum vm_core_error local_result;

    if (
        state->phase != VM_LOADER_FROZEN
        || state->transaction.load_token != token
        || state->transaction.mapping_generation != generation
        || state->transaction.semantic_pid != pid
        || (request->command == VM_CONTROL_COMMIT_LOAD
            && state->transaction.exec_replace_load_token != 0)
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    kernel_result = request->command == VM_CONTROL_ABORT_LOAD
        ? backend->abort_load(context, token, generation)
        : backend->commit_load(context, token, generation);
    if (kernel_result != SYSCALL_ABI_OK) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    local_result = request->command == VM_CONTROL_ABORT_LOAD
        ? vm_load_aborted(state, token, generation)
        : vm_load_committed(state, token, generation, pid);
    return local_result == VM_CORE_OK
        ? VM_SERVICE_OK : VM_SERVICE_ERROR_INVARIANT;
}

static enum vm_service_error service_exec_commit(
    struct vm_state *state, const struct vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum vm_control_result *result, uint64_t outputs[4]
)
{
    endpoint_t caller_endpoint = (endpoint_t)request->arguments[0];
    uint64_t staging_load_token = request->arguments[1];
    uint64_t staging_mapping_generation = request->arguments[2];
    uint64_t semantic_pid = request->arguments[3];
    uint64_t old_load_token = request->arguments[4];
    size_t caller_slot = vm_load_token_slot(old_load_token);
    const struct vm_mapping_record *caller_record;
    struct vm_exec_swap_result swap_result;

    vm_service_clear_bytes(&swap_result, sizeof(swap_result));
    if (
        state->phase != VM_LOADER_FROZEN
        || state->transaction.exec_replace_load_token != old_load_token
        || state->transaction.load_token != staging_load_token
        || state->transaction.mapping_generation != staging_mapping_generation
        || state->transaction.semantic_pid != semantic_pid
        || caller_slot >= VM_MAPPING_RECORD_CAPACITY
        || caller_slot == state->transaction.process.slot
        || state->file_pages[caller_slot] != 0
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    caller_record = &state->mapping_records[caller_slot];
    if (
        caller_record->phase != VM_MAPPING_RECORD_ACTIVE
        || caller_record->load_token != old_load_token
        || caller_record->semantic_pid != semantic_pid
        || ((caller_record->process_generation << ENDPOINT_SLOT_BITS)
            | caller_record->process_slot) != caller_endpoint
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    if (
        backend->exec_swap(
            context, caller_endpoint, staging_load_token,
            staging_mapping_generation, &swap_result
        ) != SYSCALL_ABI_OK
        || swap_result.version != VM_EXEC_SWAP_RESULT_VERSION
        || swap_result.size != VM_EXEC_SWAP_RESULT_SIZE
        || swap_result.final_load_token == 0
        || swap_result.reserved[0] != 0
        || swap_result.reserved[1] != 0
        || vm_load_token_slot(swap_result.final_load_token) != caller_slot
        || vm_exec_committed(
            state, old_load_token, staging_load_token,
            staging_mapping_generation, semantic_pid, swap_result.final_load_token
        ) != VM_CORE_OK
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    outputs[0] = swap_result.final_load_token;
    outputs[1] = staging_mapping_generation;
    return VM_SERVICE_OK;
}

static enum vm_service_error service_fork_dynamic(
    struct vm_state *state, const struct vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum vm_control_result *result
)
{
    endpoint_t parent_endpoint = (endpoint_t)request->arguments[0];
    uint64_t parent_load_token = request->arguments[1];
    uint64_t child_load_token = request->arguments[2];
    uint64_t child_mapping_generation = request->arguments[3];
    size_t parent_slot = vm_load_token_slot(parent_load_token);
    const struct vm_mapping_record *parent_record;

    if (
        state->phase != VM_LOADER_FROZEN
        || state->transaction.fork_parent_load_token != parent_load_token
        || state->transaction.load_token != child_load_token
        || state->transaction.mapping_generation != child_mapping_generation
        || parent_slot >= VM_MAPPING_RECORD_CAPACITY
        || parent_slot == state->transaction.process.slot
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    parent_record = &state->mapping_records[parent_slot];
    if (
        parent_record->phase != VM_MAPPING_RECORD_ACTIVE
        || parent_record->load_token != parent_load_token
        || ((parent_record->process_generation << ENDPOINT_SLOT_BITS)
            | parent_record->process_slot) != parent_endpoint
    ) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    return backend->fork_clone_dynamic(
        context, parent_endpoint, child_load_token, child_mapping_generation, result
    );
}

static enum vm_service_error service_release(
    struct vm_service *service, const struct vm_service_backend *backend,
    void *backend_context, const struct vm_service_request *request,
    enum vm_control_result *result, uint64_t outputs[4]
)
{
    struct vm_exit_action action;
    enum vm_core_error error;

    if (request->command == VM_CONTROL_EXEC_COMMIT) {
        return service_exec_commit(
            service->state, backend, backend_context, request, result, outputs
        );
    }
    if (request->command == VM_CONTROL_FORK_DYNAMIC) {
        return service_fork_dynamic(
            service->state, backend, backend_context, request, result
        );
    }
    if (request->command == VM_CONTROL_UPDATE_BLK) {
        endpoint_t new_blk = (endpoint_t)request->arguments[0];
        uint32_t slot_mask = (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U;
        uint32_t gen = new_blk >> ENDPOINT_SLOT_BITS;

        if (
            (new_blk & slot_mask) >= PROCESS_CAPACITY
            || gen == 0U
            || gen > ENDPOINT_GENERATION_MAX
            || new_blk == service->bindings.self
            || new_blk == service->bindings.pm
            || new_blk == service->bindings.vfs
        ) {
            *result = VM_CONTROL_RESULT_MALFORMED;
            return VM_SERVICE_OK;
        }
        service->bindings.blk = new_blk;
        *result = VM_CONTROL_RESULT_OK;
        return VM_SERVICE_OK;
    }
    if (request->command == VM_CONTROL_SYNC_CGROUP) {
        uint32_t sub_op = (uint32_t)(request->arguments[0] & UINT64_C(0xffffffff));
        endpoint_t ep = (endpoint_t)(request->arguments[0] >> 32);

        return backend->sync_cgroup(
            backend_context, sub_op, ep,
            request->arguments[1], request->arguments[2],
            result, outputs
        );
    }
    if (request->command == VM_CONTROL_COW_BREAK) {
        return backend->cow_break(
            backend_context, (endpoint_t)request->arguments[0],
            request->arguments[1], result
        );
    }
    if (request->command == VM_CONTROL_SYNC_RLIMIT
        || request->command == VM_CONTROL_SYNC_SANDBOX) {
        endpoint_t ep = (endpoint_t)request->arguments[0];
        size_t slot = ep & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);

        if (
            slot >= VM_MAPPING_RECORD_CAPACITY
            || (service->state->mapping_records[slot].phase != VM_MAPPING_RECORD_ACTIVE
                && service->state->mapping_records[slot].phase != VM_MAPPING_RECORD_FROZEN)
            || service->state->mapping_records[slot].process_generation
                != (ep >> ENDPOINT_SLOT_BITS)
        ) {
            *result = VM_CONTROL_RESULT_STATE;
            return VM_SERVICE_OK;
        }
        if (request->command == VM_CONTROL_SYNC_SANDBOX) {
            return backend->sync_sandbox(
                backend_context, ep,
                (uint32_t)request->arguments[1],
                (uint32_t)request->arguments[2],
                result
            );
        }
        return backend->sync_rlimit(
            backend_context, ep, request->arguments[1], request->arguments[2], result
        );
    }
    if (request->command != VM_CONTROL_EXIT_RELEASE) {
        return service_release_frozen(service->state, backend, backend_context, request, result);
    }
    error = vm_exit_release_begin(
        service->state, request->arguments[1],
        request->arguments[2], request->arguments[3], &action
    );
    if (error == VM_CORE_ERROR_STATE) {
        *result = VM_CONTROL_RESULT_STATE;
        return VM_SERVICE_OK;
    }
    if (
        error != VM_CORE_OK
        || backend->exit_release(backend_context, request->arguments[0],
                                 action.load_token, action.mapping_generation)
            != SYSCALL_ABI_OK
        || vm_exit_release_complete(service->state, &action) != VM_CORE_OK
    ) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    return VM_SERVICE_OK;
}

/* ---- Service initialization & IPC dispatch ---- */

static bool service_endpoint_is_concrete(endpoint_t endpoint)
{
    uint32_t slot_mask = (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation = endpoint >> ENDPOINT_SLOT_BITS;

    return endpoint != ENDPOINT_NONE && endpoint != ENDPOINT_ANY
        && (endpoint & slot_mask) < PROCESS_CAPACITY
        && generation != 0 && generation <= ENDPOINT_GENERATION_MAX;
}

static bool service_bindings_are_valid(const struct vm_service_bindings *bindings)
{
    bool blk_ok = bindings->blk == 0U
        || bindings->blk == ENDPOINT_NONE
        || (service_endpoint_is_concrete(bindings->blk)
            && bindings->blk != bindings->self
            && bindings->blk != bindings->pm
            && bindings->blk != bindings->vfs);

    return bindings->reserved == 0
        && service_endpoint_is_concrete(bindings->self)
        && service_endpoint_is_concrete(bindings->pm)
        && service_endpoint_is_concrete(bindings->vfs)
        && bindings->self != bindings->pm && bindings->self != bindings->vfs
        && bindings->pm != bindings->vfs
        && blk_ok;
}

enum vm_service_error vm_service_initialize(
    struct vm_service *service, struct vm_state *state,
    const struct vm_service_bindings *bindings
)
{
    struct vm_service_bindings captured;

    if (service == NULL || state == NULL || bindings == NULL) {
        return VM_SERVICE_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&captured, bindings, sizeof(captured));
    if (
        service->initialization_magic != 0 || !service_bindings_are_valid(&captured)
        || vm_state_validate(state) != VM_CORE_OK
        || state->phase != VM_LOADER_IDLE
        || captured.self != state->boot_info->header.self_endpoint
    ) {
        return VM_SERVICE_ERROR_ARGUMENT;
    }
    vm_service_clear_bytes(service, sizeof(*service));
    service->state = state;
    (void)micros_runtime_memcpy(&service->bindings, &captured, sizeof(service->bindings));
    service->initialization_magic = VM_SERVICE_INITIALIZATION_MAGIC;
    return VM_SERVICE_OK;
}

static bool service_instance_is_valid(const struct vm_service *service)
{
    return service->initialization_magic == VM_SERVICE_INITIALIZATION_MAGIC
        && service->state != NULL && service_bindings_are_valid(&service->bindings)
        && vm_core_validate_selected_state(service->state) == VM_CORE_OK
        && service->bindings.self == service->state->boot_info->header.self_endpoint;
}

static bool service_backend_is_complete(
    const struct vm_service_backend *backend, uint32_t command
)
{
    switch (command) {
    case VM_CONTROL_LOAD:
    case VM_CONTROL_EXEC_LOAD:
        return backend->copy_from != NULL && backend->load_begin != NULL
            && backend->scratch_map != NULL && backend->scratch_page != NULL
            && backend->scratch_commit != NULL && backend->freeze != NULL;
    case VM_CONTROL_ABORT_LOAD:
        return backend->abort_load != NULL;
    case VM_CONTROL_COMMIT_LOAD:
        return backend->commit_load != NULL;
    case VM_CONTROL_EXIT_RELEASE:
        return backend->exit_release != NULL;
    case VM_CONTROL_EXEC_COMMIT:
        return backend->exec_swap != NULL;
    case VM_CONTROL_FORK_STATIC:
        return backend->load_begin != NULL && backend->fork_clone_static != NULL;
    case VM_CONTROL_FORK_DYNAMIC:
        return backend->fork_clone_dynamic != NULL;
    case VM_CONTROL_SYNC_RLIMIT:
        return backend->sync_rlimit != NULL;
    case VM_CONTROL_SYNC_SANDBOX:
        return backend->sync_sandbox != NULL;
    case VM_CONTROL_SYNC_CGROUP:
        return backend->sync_cgroup != NULL;
    case VM_CONTROL_UPDATE_BLK:
        return true;
    case VM_CONTROL_COW_BREAK:
        return backend->cow_break != NULL;
    default:
        return false;
    }
}

enum vm_service_error vm_service_handle_message(
    struct vm_service *service, const struct vm_service_backend *backend,
    void *backend_context, const struct ipc_message *request,
    struct ipc_message *reply
)
{
    struct vm_service_request decoded;
    enum vm_control_result result;
    enum vm_service_error error;
    uint64_t outputs[4] = {0};

    if (service == NULL || backend == NULL || request == NULL || reply == NULL) {
        return VM_SERVICE_ERROR_ARGUMENT;
    }
    if (!service_instance_is_valid(service) || request->reply_token == 0) {
        return VM_SERVICE_ERROR_INVARIANT;
    }
    result = service_decode_request(service, request, &decoded);
    if (result == VM_CONTROL_RESULT_OK) {
        if (!service_backend_is_complete(backend, decoded.command)) {
            return VM_SERVICE_ERROR_ARGUMENT;
        }
        error = (decoded.command == VM_CONTROL_LOAD
                || decoded.command == VM_CONTROL_EXEC_LOAD
                || decoded.command == VM_CONTROL_FORK_STATIC)
            ? vm_service_load(service, backend, backend_context, &decoded, &result, outputs)
            : service_release(service, backend, backend_context, &decoded, &result, outputs);
        if (error != VM_SERVICE_OK) {
            return error;
        }
    }
    service_build_reply(decoded.command, result, outputs, reply);
    return VM_SERVICE_OK;
}
