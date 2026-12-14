#include "tests/qemu/vm_server_internal.h"
#include "servers/vm/vm_dynamic_runtime.h"

static micros_runtime_result_t vm_server_exit_release_wrapper(
    void *context, uint64_t exit_token, uint64_t load_token, uint64_t mapping_generation
)
{
    struct micros_vm_service *service = context;

    if (!micros_vm_dynamic_runtime_release_exit(service, exit_token, load_token, mapping_generation)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return micros_vm_service_runtime_backend()->exit_release(
        NULL, exit_token, load_token, mapping_generation
    );
}

static micros_runtime_result_t vm_server_exec_swap_wrapper(
    void *context, micros_endpoint_t caller_endpoint, uint64_t staging_load_token,
    uint64_t staging_mapping_generation, struct micros_vm_exec_swap_result *result
)
{
    struct micros_vm_service *service = context;

    if (!micros_vm_dynamic_runtime_release_exec(service, caller_endpoint)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return micros_vm_service_runtime_backend()->exec_swap(
        NULL, caller_endpoint, staging_load_token, staging_mapping_generation, result
    );
}

static enum micros_vm_service_error vm_server_fork_dynamic_wrapper(
    void *context, micros_endpoint_t parent_endpoint,
    uint64_t child_load_token, uint64_t child_mapping_generation,
    enum micros_vm_control_result *result
)
{
    struct micros_vm_service *service = context;

    return micros_vm_dynamic_runtime_fork_clone(
        service, parent_endpoint, child_load_token, child_mapping_generation, result
    );
}

static micros_runtime_result_t vm_server_abort_load_wrapper(
    void *context, uint64_t load_token, uint64_t mapping_generation
)
{
    (void)context;
    micros_vm_dynamic_runtime_reset_rlimit(load_token);
    return micros_vm_service_runtime_backend()->abort_load(
        NULL, load_token, mapping_generation
    );
}

static enum micros_vm_service_error vm_server_sync_rlimit_wrapper(
    void *context, micros_endpoint_t target_endpoint,
    uint64_t rlim_as_bytes, uint64_t rlim_data_bytes,
    enum micros_vm_control_result *result
)
{
    struct micros_vm_service *service = context;

    return micros_vm_dynamic_runtime_sync_rlimit(
        service, target_endpoint, rlim_as_bytes, rlim_data_bytes, result
    );
}

static enum micros_vm_service_error vm_server_sync_sandbox_wrapper(
    void *context, micros_endpoint_t target_endpoint,
    uint32_t sandbox_flags, uint32_t sandbox_promises,
    enum micros_vm_control_result *result
)
{
    struct micros_vm_service *service = context;

    return micros_vm_dynamic_runtime_sync_sandbox(
        service, target_endpoint, sandbox_flags, sandbox_promises, result
    );
}

static enum micros_vm_service_error vm_server_sync_cgroup_wrapper(
    void *context, uint32_t sub_op, micros_endpoint_t target_endpoint,
    uint64_t arg1, uint64_t arg2,
    enum micros_vm_control_result *result,
    uint64_t outputs[4]
)
{
    struct micros_vm_service *service = context;

    return micros_vm_dynamic_runtime_sync_cgroup(
        service, sub_op, target_endpoint, arg1, arg2, result, outputs
    );
}

bool vm_server_configure_control(struct vm_server_context *context)
{
    struct micros_vm_service_bindings bindings = {0};
    int pm_index;
    int vfs_index;

    if (context->control_mode != VM_SERVER_CONTROL_UNINITIALIZED) {
        return false;
    }
    if (micros_bootstrap_service_config.service_count < 6) {
        context->control_mode = VM_SERVER_CONTROL_STATIC_ONLY;
        return true;
    }
    pm_index = vm_server_find_service(3);
    vfs_index = vm_server_find_service(6);
    if (pm_index < 0 || vfs_index < 0) {
        return false;
    }
    bindings.self = micros_bootstrap_service_config.self_endpoint;
    bindings.pm = micros_bootstrap_service_config.services[pm_index].endpoint;
    bindings.vfs = micros_bootstrap_service_config.services[vfs_index].endpoint;
#ifdef MICROS_BUILD_MFS_ROOT
    {
        int blk_index = vm_server_find_service(5);
        if (blk_index >= 0) {
            bindings.blk = micros_bootstrap_service_config.services[blk_index].endpoint;
        }
    }
#endif
    if (
        micros_vm_service_initialize(&context->control, &context->vm_state, &bindings)
            != MICROS_VM_SERVICE_OK
    ) {
        return false;
    }
    context->control_mode = VM_SERVER_CONTROL_READY;
    return true;
}

bool vm_server_serve_control(
    struct vm_server_context *context, const struct micros_ipc_message *request
)
{
    struct micros_ipc_message reply;
#if defined(MICROS_TEST_VM_COMMAND_COUNTS)
    uint32_t command = (uint32_t)(vm_server_read_u64_le(request->payload) >> 32);

    if (!micros_vm01_service_begin(command)) {
        return false;
    }
#endif

    struct micros_vm_service_backend backend = *micros_vm_service_runtime_backend();
    backend.abort_load = vm_server_abort_load_wrapper;
    backend.exit_release = vm_server_exit_release_wrapper;
    backend.exec_swap = vm_server_exec_swap_wrapper;
    backend.fork_clone_dynamic = vm_server_fork_dynamic_wrapper;
    backend.sync_rlimit = vm_server_sync_rlimit_wrapper;
    backend.sync_sandbox = vm_server_sync_sandbox_wrapper;
    backend.sync_cgroup = vm_server_sync_cgroup_wrapper;

    if (
        context->control_mode != VM_SERVER_CONTROL_READY
        || micros_vm_service_handle_message(&context->control,
                                            &backend, &context->control,
                                            request, &reply) != MICROS_VM_SERVICE_OK
    ) {
        return false;
    }
#if defined(MICROS_TEST_VM_COMMAND_COUNTS)
    if (vm_server_read_u64_le(&reply.payload[8]) != MICROS_VM_CONTROL_RESULT_OK
        || !micros_vm01_service_finish(command)) {
        return false;
    }
#endif
    return micros_runtime_reply(request->reply_token, &reply) == MICROS_SYSCALL_ABI_OK;
}
