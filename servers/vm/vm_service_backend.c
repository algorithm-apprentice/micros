#include "servers/vm/vm_service_core.h"

#include "lib/runtime/raw_syscall.h"

static micros_runtime_result_t vm_backend_copy(
    void *context, micros_endpoint_t grantor, micros_grant_t grant,
    size_t offset, uintptr_t destination, size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_from(grantor, grant, offset, destination, size);
}

static micros_runtime_result_t vm_backend_begin(
    void *context, uint64_t reservation, struct micros_vm_load_begin_result *result
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_LOAD_BEGIN, reservation, (uintptr_t)result, sizeof(*result),
        0, 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_map(
    void *context, uint64_t token, const struct micros_vm_load_page_action *page
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_SCRATCH_MAP, token, page->virtual_address, page->physical_address,
        page->permissions, MICROS_VM_SCRATCH_VIRTUAL_ADDRESS, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static uint8_t *vm_backend_scratch(void *context)
{
    (void)context;
    return (uint8_t *)(uintptr_t)MICROS_VM_SCRATCH_VIRTUAL_ADDRESS;
}

static micros_runtime_result_t vm_backend_scratch_commit(
    void *context, uint64_t token, const struct micros_vm_load_page_action *page
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_SCRATCH_COMMIT, token, page->virtual_address, page->physical_address,
        MICROS_VM_SCRATCH_VIRTUAL_ADDRESS, 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_freeze(
    void *context, const struct micros_vm_load_freeze_plan *plan,
    struct micros_vm_load_freeze_result *result
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_LOAD_FREEZE, (uintptr_t)plan, sizeof(*plan), (uintptr_t)result,
        sizeof(*result), 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_abort(void *context, uint64_t token, uint64_t generation)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_LOAD_ABORT, token, generation, 0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_commit(void *context, uint64_t token, uint64_t generation)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_LOAD_COMMIT, token, generation, 0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_exit(
    void *context, uint64_t exit_token, uint64_t token, uint64_t generation
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_EXIT_RELEASE, exit_token, token, generation,
        0, 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_exec_swap(
    void *context, micros_endpoint_t caller_endpoint, uint64_t staging_load_token,
    uint64_t staging_mapping_generation, struct micros_vm_exec_swap_result *result
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_EXEC_SWAP, caller_endpoint, staging_load_token,
        staging_mapping_generation, (uintptr_t)result, sizeof(*result),
        0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static micros_runtime_result_t vm_backend_fork_clone_static(
    void *context, const struct micros_vm_fork_clone_plan *plan,
    struct micros_vm_load_freeze_result *result
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_VM_FORK_CLONE_STATIC, (uintptr_t)plan, sizeof(*plan),
        (uintptr_t)result, sizeof(*result), 0, 0, MICROS_SYSCALL_ABI_VM_HANDOFF
    );
}

static enum micros_vm_service_error vm_backend_fork_clone_dynamic_noop(
    void *context, micros_endpoint_t parent_endpoint,
    uint64_t child_load_token, uint64_t child_mapping_generation,
    enum micros_vm_control_result *result
)
{
    (void)context;
    (void)parent_endpoint;
    (void)child_load_token;
    (void)child_mapping_generation;
    if (result == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    *result = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

static enum micros_vm_service_error vm_backend_sync_rlimit_noop(
    void *context, micros_endpoint_t target_endpoint,
    uint64_t rlim_as_bytes, uint64_t rlim_data_bytes,
    enum micros_vm_control_result *result
)
{
    (void)context;
    (void)target_endpoint;
    (void)rlim_as_bytes;
    (void)rlim_data_bytes;
    if (result == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    *result = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

static enum micros_vm_service_error vm_backend_sync_sandbox_noop(
    void *context, micros_endpoint_t target_endpoint,
    uint32_t sandbox_flags, uint32_t sandbox_promises,
    enum micros_vm_control_result *result
)
{
    (void)context;
    (void)target_endpoint;
    (void)sandbox_flags;
    (void)sandbox_promises;
    if (result == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    *result = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

static enum micros_vm_service_error vm_backend_sync_cgroup_noop(
    void *context, uint32_t sub_op, micros_endpoint_t target_endpoint,
    uint64_t arg1, uint64_t arg2,
    enum micros_vm_control_result *result,
    uint64_t outputs[4]
)
{
    (void)context;
    (void)sub_op;
    (void)target_endpoint;
    (void)arg1;
    (void)arg2;
    (void)outputs;
    if (result == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    *result = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

const struct micros_vm_service_backend *micros_vm_service_runtime_backend(void)
{
    static const struct micros_vm_service_backend backend = {
        .copy_from = vm_backend_copy,
        .load_begin = vm_backend_begin,
        .scratch_map = vm_backend_map,
        .scratch_page = vm_backend_scratch,
        .scratch_commit = vm_backend_scratch_commit,
        .freeze = vm_backend_freeze,
        .abort_load = vm_backend_abort,
        .commit_load = vm_backend_commit,
        .exit_release = vm_backend_exit,
        .exec_swap = vm_backend_exec_swap,
        .fork_clone_static = vm_backend_fork_clone_static,
        .fork_clone_dynamic = vm_backend_fork_clone_dynamic_noop,
        .sync_rlimit = vm_backend_sync_rlimit_noop,
        .sync_sandbox = vm_backend_sync_sandbox_noop,
        .sync_cgroup = vm_backend_sync_cgroup_noop,
    };

    return &backend;
}
