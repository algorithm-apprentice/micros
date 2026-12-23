#ifndef MICROS_SERVERS_VM_SERVICE_CORE_H
#define MICROS_SERVERS_VM_SERVICE_CORE_H

#include "micros/runtime.h"
#include "micros/vm.h"
#include "micros/vm_service.h"
#include "servers/vm/vm_core.h"

enum vm_service_error {
    VM_SERVICE_OK = 0,
    VM_SERVICE_ERROR_ARGUMENT,
    VM_SERVICE_ERROR_INVARIANT,
};

struct vm_service_bindings {
    endpoint_t self;
    endpoint_t pm;
    endpoint_t vfs;
    uint32_t reserved;
    endpoint_t blk;
};

struct vm_service {
    uint64_t initialization_magic;
    struct vm_state *state;
    struct vm_service_bindings bindings;
};

struct vm_service_backend {
    micros_runtime_result_t (*copy_from)(
        void *context, endpoint_t grantor, grant_t grant,
        size_t offset, uintptr_t destination, size_t size
    );
    micros_runtime_result_t (*load_begin)(
        void *context, uint64_t reservation, struct vm_load_begin_result *result
    );
    micros_runtime_result_t (*scratch_map)(
        void *context, uint64_t token, const struct vm_load_page_action *page
    );
    uint8_t *(*scratch_page)(void *context);
    micros_runtime_result_t (*scratch_commit)(
        void *context, uint64_t token, const struct vm_load_page_action *page
    );
    micros_runtime_result_t (*freeze)(
        void *context, const struct vm_load_freeze_plan *plan,
        struct vm_load_freeze_result *result
    );
    micros_runtime_result_t (*abort_load)(void *context, uint64_t token, uint64_t generation);
    micros_runtime_result_t (*commit_load)(void *context, uint64_t token, uint64_t generation);
    micros_runtime_result_t (*exit_release)(
        void *context, uint64_t exit_token, uint64_t load_token, uint64_t generation
    );
    micros_runtime_result_t (*exec_swap)(
        void *context, endpoint_t caller_endpoint, uint64_t staging_load_token,
        uint64_t staging_mapping_generation, struct vm_exec_swap_result *result
    );
    micros_runtime_result_t (*fork_clone_static)(
        void *context, const struct vm_fork_clone_plan *plan,
        struct vm_load_freeze_result *result
    );
    enum vm_service_error (*fork_clone_dynamic)(
        void *context, endpoint_t parent_endpoint,
        uint64_t child_load_token, uint64_t child_mapping_generation,
        enum vm_control_result *result
    );
    enum vm_service_error (*sync_rlimit)(
        void *context, endpoint_t target_endpoint,
        uint64_t rlim_as_bytes, uint64_t rlim_data_bytes,
        enum vm_control_result *result
    );
    enum vm_service_error (*sync_sandbox)(
        void *context, endpoint_t target_endpoint,
        uint32_t sandbox_flags, uint32_t sandbox_promises,
        enum vm_control_result *result
    );
    enum vm_service_error (*sync_cgroup)(
        void *context, uint32_t sub_op, endpoint_t target_endpoint,
        uint64_t arg1, uint64_t arg2,
        enum vm_control_result *result,
        uint64_t outputs[4]
    );
    enum vm_service_error (*cow_break)(
        void *context, endpoint_t target_endpoint,
        uint64_t virtual_address,
        enum vm_control_result *result
    );
};

enum vm_service_error vm_service_initialize(
    struct vm_service *service, struct vm_state *state,
    const struct vm_service_bindings *bindings
);
const struct vm_service_backend *vm_service_runtime_backend(void);
enum vm_service_error vm_service_handle_message(
    struct vm_service *service, const struct vm_service_backend *backend,
    void *backend_context, const struct ipc_message *request,
    struct ipc_message *reply
);

#endif
