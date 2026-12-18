#include "servers/vm/vm_service_internal.h"
#include "lib/vm/vm_load_token.h"

static enum micros_vm_service_error service_release_frozen(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum micros_vm_control_result *result
)
{
    uint64_t token = request->arguments[0];
    uint64_t generation = request->arguments[1];
    uint64_t pid = request->arguments[2];
    micros_runtime_result_t kernel_result;
    enum micros_vm_core_error local_result;

    if (
        state->phase != MICROS_VM_LOADER_FROZEN
        || state->transaction.load_token != token
        || state->transaction.mapping_generation != generation
        || state->transaction.semantic_pid != pid
        || (request->command == MICROS_VM_CONTROL_COMMIT_LOAD
            && state->transaction.exec_replace_load_token != 0)
    ) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    kernel_result = request->command == MICROS_VM_CONTROL_ABORT_LOAD
        ? backend->abort_load(context, token, generation)
        : backend->commit_load(context, token, generation);
    if (kernel_result != MICROS_SYSCALL_ABI_OK) {
        return MICROS_VM_SERVICE_ERROR_INVARIANT;
    }
    local_result = request->command == MICROS_VM_CONTROL_ABORT_LOAD
        ? micros_vm_load_aborted(state, token, generation)
        : micros_vm_load_committed(state, token, generation, pid);
    return local_result == MICROS_VM_CORE_OK
        ? MICROS_VM_SERVICE_OK : MICROS_VM_SERVICE_ERROR_INVARIANT;
}

static enum micros_vm_service_error service_exec_commit(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum micros_vm_control_result *result, uint64_t outputs[4]
)
{
    micros_endpoint_t caller_endpoint = (micros_endpoint_t)request->arguments[0];
    uint64_t staging_load_token = request->arguments[1];
    uint64_t staging_mapping_generation = request->arguments[2];
    uint64_t semantic_pid = request->arguments[3];
    uint64_t old_load_token = request->arguments[4];
    size_t caller_slot = micros_vm_load_token_slot(old_load_token);
    const struct micros_vm_mapping_record *caller_record;
    struct micros_vm_exec_swap_result swap_result = {0};

    if (
        state->phase != MICROS_VM_LOADER_FROZEN
        || state->transaction.exec_replace_load_token != old_load_token
        || state->transaction.load_token != staging_load_token
        || state->transaction.mapping_generation != staging_mapping_generation
        || state->transaction.semantic_pid != semantic_pid
        || caller_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
        || caller_slot == state->transaction.process.slot
        || state->file_pages[caller_slot] != 0
    ) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    caller_record = &state->mapping_records[caller_slot];
    if (
        caller_record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || caller_record->load_token != old_load_token
        || caller_record->semantic_pid != semantic_pid
        || ((caller_record->process_generation << MICROS_ENDPOINT_SLOT_BITS)
            | caller_record->process_slot) != caller_endpoint
    ) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    if (
        backend->exec_swap(
            context, caller_endpoint, staging_load_token,
            staging_mapping_generation, &swap_result
        ) != MICROS_SYSCALL_ABI_OK
        || swap_result.version != MICROS_VM_EXEC_SWAP_RESULT_VERSION
        || swap_result.size != MICROS_VM_EXEC_SWAP_RESULT_SIZE
        || swap_result.final_load_token == 0
        || swap_result.reserved[0] != 0
        || swap_result.reserved[1] != 0
        || micros_vm_load_token_slot(swap_result.final_load_token) != caller_slot
        || micros_vm_exec_committed(
            state, old_load_token, staging_load_token,
            staging_mapping_generation, semantic_pid, swap_result.final_load_token
        ) != MICROS_VM_CORE_OK
    ) {
        return MICROS_VM_SERVICE_ERROR_INVARIANT;
    }
    outputs[0] = swap_result.final_load_token;
    outputs[1] = staging_mapping_generation;
    return MICROS_VM_SERVICE_OK;
}

static enum micros_vm_service_error service_fork_dynamic(
    struct micros_vm_state *state, const struct micros_vm_service_backend *backend,
    void *context, const struct vm_service_request *request,
    enum micros_vm_control_result *result
)
{
    micros_endpoint_t parent_endpoint = (micros_endpoint_t)request->arguments[0];
    uint64_t parent_load_token = request->arguments[1];
    uint64_t child_load_token = request->arguments[2];
    uint64_t child_mapping_generation = request->arguments[3];
    size_t parent_slot = micros_vm_load_token_slot(parent_load_token);
    const struct micros_vm_mapping_record *parent_record;

    if (
        state->phase != MICROS_VM_LOADER_FROZEN
        || state->transaction.fork_parent_load_token != parent_load_token
        || state->transaction.load_token != child_load_token
        || state->transaction.mapping_generation != child_mapping_generation
        || parent_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
        || parent_slot == state->transaction.process.slot
    ) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    parent_record = &state->mapping_records[parent_slot];
    if (
        parent_record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || parent_record->load_token != parent_load_token
        || ((parent_record->process_generation << MICROS_ENDPOINT_SLOT_BITS)
            | parent_record->process_slot) != parent_endpoint
    ) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    return backend->fork_clone_dynamic(
        context, parent_endpoint, child_load_token, child_mapping_generation, result
    );
}

enum micros_vm_service_error vm_service_release(
    struct micros_vm_service *service, const struct micros_vm_service_backend *backend,
    void *backend_context, const struct vm_service_request *request,
    enum micros_vm_control_result *result, uint64_t outputs[4]
)
{
    struct micros_vm_exit_action action;
    enum micros_vm_core_error error;

    if (request->command == MICROS_VM_CONTROL_EXEC_COMMIT) {
        return service_exec_commit(
            service->state, backend, backend_context, request, result, outputs
        );
    }
    if (request->command == MICROS_VM_CONTROL_FORK_DYNAMIC) {
        return service_fork_dynamic(
            service->state, backend, backend_context, request, result
        );
    }
    if (request->command == MICROS_VM_CONTROL_UPDATE_BLK) {
        micros_endpoint_t new_blk = (micros_endpoint_t)request->arguments[0];
        uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;
        uint32_t gen = new_blk >> MICROS_ENDPOINT_SLOT_BITS;

        if (
            (new_blk & slot_mask) >= MICROS_PROCESS_CAPACITY
            || gen == 0U
            || gen > MICROS_ENDPOINT_GENERATION_MAX
            || new_blk == service->bindings.self
            || new_blk == service->bindings.pm
            || new_blk == service->bindings.vfs
        ) {
            *result = MICROS_VM_CONTROL_RESULT_MALFORMED;
            return MICROS_VM_SERVICE_OK;
        }
        service->bindings.blk = new_blk;
        *result = MICROS_VM_CONTROL_RESULT_OK;
        return MICROS_VM_SERVICE_OK;
    }
    if (request->command == MICROS_VM_CONTROL_SYNC_CGROUP) {
        uint32_t sub_op = (uint32_t)(request->arguments[0] & UINT64_C(0xffffffff));
        micros_endpoint_t ep = (micros_endpoint_t)(request->arguments[0] >> 32);

        return backend->sync_cgroup(
            backend_context, sub_op, ep,
            request->arguments[1], request->arguments[2],
            result, outputs
        );
    }
    if (request->command == MICROS_VM_CONTROL_SYNC_RLIMIT
        || request->command == MICROS_VM_CONTROL_SYNC_SANDBOX) {
        micros_endpoint_t ep = (micros_endpoint_t)request->arguments[0];
        size_t slot = ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);

        if (
            slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
            || (service->state->mapping_records[slot].phase != MICROS_VM_MAPPING_RECORD_ACTIVE
                && service->state->mapping_records[slot].phase != MICROS_VM_MAPPING_RECORD_FROZEN)
            || service->state->mapping_records[slot].process_generation
                != (ep >> MICROS_ENDPOINT_SLOT_BITS)
        ) {
            *result = MICROS_VM_CONTROL_RESULT_STATE;
            return MICROS_VM_SERVICE_OK;
        }
        if (request->command == MICROS_VM_CONTROL_SYNC_SANDBOX) {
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
    if (request->command != MICROS_VM_CONTROL_EXIT_RELEASE) {
        return service_release_frozen(service->state, backend, backend_context, request, result);
    }
    error = micros_vm_exit_release_begin(service->state, request->arguments[1],
                                        request->arguments[2], request->arguments[3], &action);
    if (error == MICROS_VM_CORE_ERROR_STATE) {
        *result = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    if (
        error != MICROS_VM_CORE_OK
        || backend->exit_release(backend_context, request->arguments[0],
                                 action.load_token, action.mapping_generation)
            != MICROS_SYSCALL_ABI_OK
        || micros_vm_exit_release_complete(service->state, &action) != MICROS_VM_CORE_OK
    ) {
        return MICROS_VM_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_VM_SERVICE_OK;
}
